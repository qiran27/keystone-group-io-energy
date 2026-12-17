#!/usr/bin/env python3
"""Ubuntu x86_64 open-loop HTTP signing load generator and independent verifier.

Python source, not a RISC-V executable. ECDSA verification uses Ubuntu's native
cryptography/OpenSSL package; the board never runs the client's verification.
"""
import argparse
import asyncio
import base64
import csv
import hashlib
import hmac
import json
import math
import platform
import sys
from pathlib import Path
from urllib.parse import urlsplit
from common import *
import cryptography
from cryptography.hazmat.primitives import hashes
from cryptography.hazmat.primitives.asymmetric import ec, utils

CONNECTION_SETUP = "sequential-http-preflight-v1"
WEB_TEST_KEY = b"keystone-web-hmac-public-test-key-v1"


async def preflight_connections(connections):
    # Complete HTTP acceptance before opening the next socket. TCP connect alone
    # can finish while the low-frequency server still has a full accept queue.
    for connection in connections:
        await connection.call("GET", "/clock")


def payload(ident, size):
    return bytes(((ident >> ((i % 8) * 8)) ^ (i * 37)) & 255 for i in range(size))


def verify_rows(rows, size, pinned):
    first = pinned or rows[0]["public_key_hex"]
    public = ec.EllipticCurvePublicKey.from_encoded_point(ec.SECP256R1(), b"\x04" + bytes.fromhex(first))
    for row in rows:
        if row["public_key_hex"] != first:
            raise ValueError("signature key differs from pinned/first benchmark key")
        sig = bytes.fromhex(row["signature_raw_rs_hex"])
        if len(sig) != 64:
            raise ValueError("invalid signature length")
        der = utils.encode_dss_signature(int.from_bytes(sig[:32], "big"), int.from_bytes(sig[32:], "big"))
        public.verify(der, payload(row["id"], size), ec.ECDSA(hashes.SHA256()))
        row["verified"] = 1
    return first


async def run_round(args, cfg, control, root):
    total, burst, interval, size = (cfg[k] for k in ("requests", "burst", "interval_us", "input_bytes"))
    integer(total, 1, 100000); integer(size, 0, 1024)
    integer(interval, 1, 60000000); integer(burst, 1, 100000)
    rid = cfg["round_id"]
    directory = root / hashlib.sha256(rid.encode()).hexdigest()[:24]
    directory.mkdir(exist_ok=False)
    info = {"revision": REVISION, "config": cfg, "platform": platform.platform(),
            "machine": platform.machine(), "connections": args.connections,
            "python": platform.python_version(), "cryptography": cryptography.__version__,
            "http_parser": h11.__version__,
            "connection_setup": CONNECTION_SETUP,
            "verification_scope": "client-after-last-response-outside-board-service-window",
            "clock": "client-CLOCK_MONOTONIC_RAW", "tls": False,
            "key_trust": "pinned" if args.public_key_hex else "explicit-benchmark-TOFU",
            "pass": False}
    rows = [None] * total
    workload=cfg.get("workload","sign")
    if workload not in ("sign","hmac","json"): raise ValueError("unsupported workload")
    info.update(workload=workload,correctness_probe=cfg.get("negative_probe",False),
                model_provenance="placeholder-not-measured" if cfg.get("model_placeholder") else "not-placeholder",
                energy_comparison_eligible=not (cfg.get("negative_probe",False) or cfg.get("model_placeholder",False)))
    info["input_plan_sha256"]=hashlib.sha256(json_bytes({"version":"web-plan-v1",
        "workload":workload,"requests":total,"burst":burst,"interval_us":interval,"bytes":size,
        "negative_probe":cfg.get("negative_probe",False)})).hexdigest()
    # Prepare tags/encodings before the service window; never include HMAC generation in offered load.
    prepared=[]
    if workload=="hmac":
        if size!=256: raise ValueError("HMAC requires 256 raw message bytes")
        for ident in range(1,total+1):
            msg=payload(ident,size); tag=hmac.new(WEB_TEST_KEY,msg,hashlib.sha256).digest()
            if cfg.get("negative_probe") and ident==1: tag=bytes([tag[0]^1])+tag[1:]
            if cfg.get("negative_probe") and ident==2: msg=bytes([msg[0]^1])+msg[1:]
            prepared.append({"round_id":rid,"id":ident,"key_version":1,
                "input":base64.b64encode(msg).decode("ascii"),"hmac":base64.b64encode(tag).decode("ascii")})
    workers, ack_task = [], None
    pool = [HttpClient(args.host, args.port, args.token) for _ in range(args.connections)]
    ack_client = HttpClient(args.host, args.port, args.token)
    ack_pending, ack_stop = [], asyncio.Event()
    try:
        print("[client] READY round=%s; preparing %d keep-alive connections before measurement" %
              (rid, args.connections), flush=True)
        await preflight_connections(pool + [ack_client])
        print("[client] connection pool ready; aligning clocks", flush=True)
        clocks = []
        for _ in range(9):
            t0 = raw_ns()
            sample, t3 = await control.call("GET", "/clock")
            t1, t2 = sample["receive_raw_ns"], sample["send_raw_ns"]
            transit = (t3 - t0) - (t2 - t1)
            if transit < 0:
                raise ValueError("clock sample inconsistent")
            clocks.append({"client_send": t0, "board_receive": t1, "board_send": t2, "client_receive": t3,
                           "offset_ns": ((t1-t0)+(t2-t3))//2, "uncertainty_ns": (transit+1)//2})
        best = min(clocks, key=lambda x: x["uncertainty_ns"])
        if best["uncertainty_ns"] > 10000000:
            raise ValueError("network clock uncertainty >10ms; fix the measurement network")
        begin = raw_ns() + 2000000000
        info.update(clock_samples=clocks, clock_alignment=best, client_begin_raw_ns=begin)
        await control.call("POST", "/start", {"round_id": rid, "begin_board_raw_ns": begin + best["offset_ns"],
                                               "uncertainty_ns": best["uncertainty_ns"]})
        print("[client] START round=%s requests=%d rate=%.6f/s; scheduled input span=%.1fs" %
              (rid, total, 1e6*burst/interval, ((total-1)//burst)*interval/1e6), flush=True)
        queue = asyncio.Queue()  # Open-loop arrivals do not wait for a free connection.

        async def produce():
            for first in range(1, total + 1, burst):
                planned = ((first - 1) // burst) * interval * 1000
                while raw_ns() < begin + planned:
                    await asyncio.sleep(max(0, (begin + planned - raw_ns()) / 1e9))
                for ident in range(first, min(total + 1, first + burst)):
                    queue.put_nowait((ident, planned))
            for _ in pool:
                queue.put_nowait(None)

        async def consume(connection):
            while True:
                item = await queue.get()
                if item is None:
                    return
                ident, scheduled = item
                sent = raw_ns() - begin
                if workload=="hmac":
                    result,complete=await connection.call("POST","/v1/transit/verify/bench-hmac",prepared[ident-1])
                    data=result["data"]
                    expected=not (cfg.get("negative_probe") and ident<=2)
                    if data.get("algorithm")!="hmac-sha256" or type(data.get("valid")) is not bool or data["valid"]!=expected:
                        raise ValueError("HMAC acceptance/rejection mismatch")
                elif workload=="json":
                    result,complete=await connection.call("GET","/json?round_id=%s&id=%d"%(rid,ident))
                    if result!={"message":"Hello, World!"}: raise ValueError("JSON result mismatch")
                    data={"id":int(connection.last_headers[b"x-request-id"]),"worker":int(connection.last_headers[b"x-worker-id"])}
                else:
                    result, complete = await connection.call("POST", "/v1/transit/sign/bench-sign",
                        {"round_id": rid, "id": ident, "key_version": 1,
                         "input": base64.b64encode(payload(ident, size)).decode("ascii")})
                    data = result["data"]
                if data["id"] != ident or (workload=="sign" and (data["algorithm"] != "ecdsa-p256-sha256" or data["key_version"] != 1)):
                    raise ValueError("response ID/algorithm/key version mismatch")
                elapsed = complete - begin
                row = {"id": ident, "scheduled_ns": scheduled, "sent_ns": sent, "received_ns": elapsed,
                       "latency_ns": elapsed-scheduled, "send_lateness_ns": sent-scheduled,
                       "worker": data["worker"], "key_version": 1, "verified": int(workload!="sign"),
                       "workload":workload,"authentication_valid":data.get("valid",""),
                       "public_key_hex": data.get("public_key_hex",""), "signature_raw_rs_hex": data.get("signature_raw_rs_hex","")}
                rows[ident-1] = row
                ack_pending.append((ident, elapsed))

        async def receipts():
            while not ack_stop.is_set() or ack_pending:
                await asyncio.sleep(.05)
                watermark = raw_ns() - begin
                if watermark < 0:
                    continue
                batch = ack_pending[:]
                ack_pending.clear()
                chunks = [batch[i:i+1000] for i in range(0, len(batch), 1000)] or [[]]
                for i, chunk in enumerate(chunks):
                    data = {"round_id": rid, "receipts": chunk}
                    if i == len(chunks)-1:
                        data["watermark_ns"] = watermark
                    await ack_client.call("POST", "/receipts", data)

        ack_task = asyncio.create_task(receipts())
        workers = [asyncio.create_task(consume(c)) for c in pool]
        producer = asyncio.create_task(produce())
        workers.append(producer)
        # A receipt failure must abort, not leave the producer running silently.
        work = asyncio.gather(*workers)
        done, _ = await asyncio.wait([work, ack_task], return_when=asyncio.FIRST_COMPLETED)
        if ack_task in done:
            await ack_task
            raise RuntimeError("receipt reporter stopped early")
        await work
        ack_stop.set()
        await ack_task
        if any(r is None for r in rows):
            raise ValueError("missing responses")
        last = max(r["received_ns"] for r in rows)
        info.update(client_end_raw_ns=begin+last, service_ns=last)
        await control.call("POST", "/finish", {"round_id": rid, "last_received_ns": last})
        end_clocks=[]
        for _ in range(5):
            t0=raw_ns()
            sample,t3=await control.call("GET", "/clock")
            t1,t2=sample["receive_raw_ns"],sample["send_raw_ns"]
            transit=(t3-t0)-(t2-t1)
            if transit<0:
                raise ValueError("final clock sample inconsistent")
            end_clocks.append({"offset_ns":((t1-t0)+(t2-t3))//2,"uncertainty_ns":(transit+1)//2})
        final_clock=min(end_clocks,key=lambda x:x["uncertainty_ns"])
        info.update(final_clock_alignment=final_clock,
                    clock_offset_change_ns=final_clock["offset_ns"]-best["offset_ns"])
        # Deliberately after FINISH: neither board energy nor HTTP response SLO
        # includes the offline ECDSA validation or CSV writing.
        public = verify_rows(rows, size, args.public_key_hex) if workload=="sign" else "not-applicable"
        delays = sorted(r["latency_ns"] for r in rows)
        on_time = sum(x <= cfg["deadline_ms"]*1000000 for x in delays)
        info.update(public_key_hex=public, verified=total, received=total,
                    p95_ns=delays[math.ceil(total*.95)-1], p99_ns=delays[math.ceil(total*.99)-1],
                    target_quantile_ns=delays[math.ceil(total*cfg["percentile"]/100)-1],
                    on_time_ratio=on_time/total, slo_met=100*on_time >= cfg["percentile"]*total,
                    max_send_lateness_ns=max(r["send_lateness_ns"] for r in rows))
        await control.call("POST", "/verified", {"round_id": rid, "verified": total, "public_key_hex": public})
        info["pass"] = True
        print("[client] PASS %s mode=%s rate=%.6f P95=%.3fms SLO=%s" %
              (directory.name, cfg["mode"], 1e6*burst/interval, info["p95_ns"]/1e6, info["slo_met"]), flush=True)
    except BaseException as e:
        info["error"] = str(e)
        for task in workers:
            task.cancel()
        if ack_task:
            ack_task.cancel()
        await asyncio.gather(*workers, *([ack_task] if ack_task else []), return_exceptions=True)
        try:
            await control.call("POST", "/abort", {"round_id": rid, "error": str(e)[:200]})
        except Exception:
            pass
        raise
    finally:
        await asyncio.gather(*(c.close() for c in pool), ack_client.close(), return_exceptions=True)
        complete_rows = [r for r in rows if r is not None]
        if complete_rows:
            with (directory / "requests.csv").open("x", newline="") as f:
                writer = csv.DictWriter(f, fieldnames=list(complete_rows[0]))
                writer.writeheader(); writer.writerows(complete_rows)
        (directory / "client.json").write_text(json.dumps(info, indent=2) + "\n")


async def main(args):
    parsed = urlsplit(args.url)
    if parsed.scheme != "http" or not parsed.hostname or parsed.path not in ("", "/"):
        raise ValueError("use http://BOARD_IP:8080 on an isolated test network")
    args.host, args.port = parsed.hostname, parsed.port or 80
    args.token = Path(args.token_file).read_text().strip()
    if not args.public_key_hex and not args.trust_benchmark_key:
        raise ValueError("provide a pinned --public-key-hex or explicitly --trust-benchmark-key")
    if not 1 <= args.connections <= 256 or args.cases < 1:
        raise ValueError("invalid connection/case count")
    root = Path(args.output); root.mkdir(parents=True, exist_ok=True)
    seen, count = set(), 0
    until = raw_ns() + int(args.wait_seconds*1e9)
    next_notice = 0
    print("[client] %s; waiting for %s, cases=%d" %
          (CONNECTION_SETUP, args.url, args.cases), flush=True)
    while count < args.cases:
        remaining = (until - raw_ns()) / 1e9
        if remaining <= 0:
            raise TimeoutError("no next ready round within wait timeout")
        control = HttpClient(args.host, args.port, args.token)
        try:
            status, _ = await asyncio.wait_for(control.call("GET", "/status"), min(10, remaining))
        except (OSError, EOFError, ConnectionError, asyncio.TimeoutError):
            if raw_ns() >= next_notice:
                print("[client] WAIT reconnecting /status; completed=%d/%d" %
                      (count, args.cases), flush=True)
                next_notice = raw_ns() + 30000000000
        else:
            cfg = status.get("config")
            if status["state"] == "ready" and cfg and cfg["round_id"] not in seen:
                if cfg["revision"] != REVISION:
                    raise ValueError("gateway/runner revision mismatch")
                await run_round(args, cfg, control, root)
                seen.add(cfg["round_id"]); count += 1
                until = raw_ns() + int(args.wait_seconds*1e9)
                continue
            else:
                if raw_ns() >= next_notice:
                    print("[client] WAIT server state=%s; completed=%d/%d" %
                          (status.get("state"), count, args.cases), flush=True)
                    next_notice = raw_ns() + 30000000000
        finally:
            await control.close()
        await asyncio.sleep(min(1, max(0, (until - raw_ns()) / 1e9)))
    print("[client] ALL COMPLETE: %d/%d" % (count, args.cases), flush=True)


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--url", required=True)
    p.add_argument("--token-file", required=True)
    p.add_argument("--output", required=True)
    p.add_argument("--cases", type=int, default=1)
    p.add_argument("--connections", type=int, default=256)
    p.add_argument("--wait-seconds", type=int, default=7200)
    p.add_argument("--public-key-hex")
    p.add_argument("--trust-benchmark-key", action="store_true")
    asyncio.run(main(p.parse_args()))
