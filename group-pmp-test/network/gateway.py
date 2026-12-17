#!/usr/bin/env python3
"""CPU0 HTTP benchmark frontend; no private key or signing implementation."""
import argparse
import asyncio
import base64
import hmac
import json
import os
import platform
import signal
import socket
import struct
from pathlib import Path
from urllib.parse import urlsplit, parse_qs
from common import *


class Gateway:
    def __init__(self, args):
        self.args = args
        self.token = Path(args.token_file).read_text().strip()
        if len(self.token) < 24 or any(c.isspace() for c in self.token):
            raise ValueError("benchmark token needs >=24 non-whitespace characters")
        self.config = None
        self.writer = None
        self.state = "waiting-runner"
        self.begin = 0
        self.pending, self.receipts = {}, {}
        self.connected = 0
        self.responses = 0
        self.log = {"revision": REVISION, "tls": False, "benchmark_only": True,
                    "python": platform.python_version(), "http_parser": h11.__version__,
                    "bind": getattr(args,"bind",None), "cpu": getattr(args,"cpu",None)}

    async def ipc(self):
        for _ in range(1800):
            try:
                reader, self.writer = await asyncio.open_unix_connection(self.args.socket)
                break
            except (FileNotFoundError, ConnectionRefusedError):
                await asyncio.sleep(.1)
        else:
            raise RuntimeError("runner IPC did not start")
        while True:
            kind, ident, body = await read_frame(reader)
            if kind == HELLO and self.config is None:
                self.config = json_load(body)
                self.state = "ready"
                self.log["config"] = self.config
                print("[sign-http] READY round=" + self.config["round_id"], flush=True)
            elif kind == RESPONSE and len(body) == 136 and ident in self.pending:
                future = self.pending[ident]
                if future.done():
                    raise ValueError("duplicate enclave result")
                self.responses += 1
                future.set_result({"id": ident, "worker": struct.unpack("!Q", body[:8])[0],
                                   "key_version": 1, "algorithm": "ecdsa-p256-sha256",
                                   "public_key_hex": body[8:72].hex(), "signature_raw_rs_hex": body[72:].hex()})
            else:
                raise ValueError("unexpected IPC frame")

    async def route(self, method, path, body):
        if method == b"GET" and path == b"/status":
            return {"state": self.state, "config": self.config, "revision": REVISION}
        if method == b"GET" and path == b"/clock":
            receive = raw_ns()
            return {"receive_raw_ns": receive, "send_raw_ns": raw_ns()}
        if self.config and self.config.get("workload")=="json" and method==b"GET" and path.startswith(b"/json?"):
            query=parse_qs(urlsplit(path.decode("ascii")).query,strict_parsing=True)
            if set(query)!={"id","round_id"} or any(len(x)!=1 for x in query.values()):
                raise ValueError("invalid JSON request identity")
            body=json_bytes({"id":int(query["id"][0]),"round_id":query["round_id"][0],"key_version":1})
            method,path=b"POST",b"/json"
        if method != b"POST" or self.config is None:
            raise ValueError("unsupported request or service not ready")
        data = json_load(body)
        if not isinstance(data, dict) or data.get("round_id") != self.config["round_id"]:
            raise ValueError("wrong round")
        total = self.config["requests"]
        if path == b"/start":
            if self.state != "ready":
                raise ValueError("round already started")
            begin = integer(data.get("begin_board_raw_ns"), raw_ns() + 100000000, raw_ns() + 10000000000)
            uncertainty = integer(data.get("uncertainty_ns"), 0, 10000000)
            self.begin = begin
            self.state = "running"
            self.log.update(start=data)
            await write_frame(self.writer, START, body=struct.pack("!QQ", begin, uncertainty))
            return {"started": True}
        workload=self.config.get("workload","sign")
        endpoint={"sign":b"/v1/transit/sign/bench-sign","hmac":b"/v1/transit/verify/bench-hmac","json":b"/json"}[workload]
        if path == endpoint:
            if self.state != "running":
                raise ValueError("service not running")
            ident = integer(data.get("id"), 1, total)
            if ident in self.pending or data.get("key_version") != 1:
                raise ValueError("duplicate ID or unsupported key version")
            content = b"" if workload=="json" else base64.b64decode(data["input"], validate=True)
            if len(content) != self.config["input_bytes"]:
                raise ValueError("input length mismatch")
            if workload=="hmac":
                tag=base64.b64decode(data["hmac"],validate=True)
                if len(tag)!=32: raise ValueError("invalid HMAC tag length")
                content+=tag
            future = asyncio.get_running_loop().create_future()
            self.pending[ident] = future
            await write_frame(self.writer, REQUEST, ident, content)
            result=await asyncio.wait_for(asyncio.shield(future),3300)
            if workload=="hmac":
                raw=bytes.fromhex(result["signature_raw_rs_hex"])
                if raw[0] not in (0,1) or any(raw[1:]): raise ValueError("invalid Worker HMAC result")
                return {"data":{"id":ident,"worker":result["worker"],"algorithm":"hmac-sha256","valid":bool(raw[0])}}
            if workload=="json":
                raw=bytes.fromhex(result["signature_raw_rs_hex"]).split(b"\0",1)[0]
                if json_load(raw)!={"message":"Hello, World!"}: raise ValueError("invalid Worker JSON")
                return (raw,ident,result["worker"])
            return {"data": result}
        if path == b"/receipts":
            rows = data.get("receipts")
            if self.state != "running" or not isinstance(rows, list) or len(rows) > 1000:
                raise ValueError("receipt batch invalid")
            for ident, stamp in rows:
                integer(ident, 1, total)
                integer(stamp, 1, 3600000000000)
                if ident in self.receipts or ident not in self.pending or not self.pending[ident].done():
                    raise ValueError("duplicate/unsolicited receipt")
                self.receipts[ident] = stamp
                await write_frame(self.writer, ACK, ident, struct.pack("!Q", stamp))
            if "watermark_ns" in data:
                stamp = integer(data["watermark_ns"], 0, 3600000000000)
                await write_frame(self.writer, WATERMARK, body=struct.pack("!Q", stamp))
            return {"acknowledged": len(rows)}
        if path == b"/finish":
            if self.state != "running" or len(self.receipts) != total or self.responses != total:
                raise ValueError("incomplete round")
            elapsed = integer(data.get("last_received_ns"), 1, 3600000000000)
            if elapsed != max(self.receipts.values()):
                raise ValueError("finish timestamp mismatch")
            await write_frame(self.writer, FINISH, body=struct.pack("!Q", elapsed))
            self.state = "awaiting-verification"
            self.log["finish"] = data
            return {"finished": True}
        if path == b"/verified":
            if self.state != "awaiting-verification" or data.get("verified") != total:
                raise ValueError("verification incomplete")
            self.log["verification"] = data
            await write_frame(self.writer, VERIFIED, total)
            self.state = "complete"
            self.persist()
            return {"complete": True}
        if path == b"/abort":
            await write_frame(self.writer, ABORT)
            self.state = "failed"
            self.log["error"] = str(data.get("error", "client aborted"))[:1000]
            self.persist()
            return {"aborted": True}
        raise ValueError("unknown endpoint")

    def persist(self):
        self.log.update(state=self.state, requests_received=len(self.pending),
                        responses=self.responses, client_receipts=len(self.receipts))
        Path(self.args.output).write_text(json.dumps(self.log, indent=2) + "\n")

    async def http(self, reader, writer):
        self.connected += 1
        if self.connected > 512:
            writer.close(); self.connected -= 1
            return
        writer.get_extra_info("socket").setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        conn = h11.Connection(h11.SERVER, max_incomplete_event_size=8192)
        try:
            while True:
                req, body = await message(conn, reader)
                auth = [v for k, v in req.headers if k == b"authorization"]
                if len(auth) != 1 or not hmac.compare_digest(auth[0], ("Bearer " + self.token).encode()):
                    await send_json(conn, writer, 401, {"error": "benchmark token required"})
                else:
                    try:
                        response = await self.route(req.method, req.target, body)
                        if isinstance(response,tuple):
                            await send_body(conn,writer,200,response[0],[("X-Request-Id",str(response[1])),("X-Worker-Id",str(response[2]))])
                        else:
                            await send_json(conn, writer, 200, response)
                    except (ValueError, KeyError, TypeError, asyncio.TimeoutError) as e:
                        await send_json(conn, writer, 400, {"error": str(e)[:200]})
                if conn.our_state is h11.MUST_CLOSE or conn.their_state is h11.MUST_CLOSE:
                    break
                conn.start_next_cycle()
        except (EOFError, ConnectionError, OSError, ValueError, h11.ProtocolError, asyncio.TimeoutError):
            pass
        finally:
            writer.close()
            self.connected -= 1


async def main(args):
    os.sched_setaffinity(0, {args.cpu})
    gateway = Gateway(args)
    server = await asyncio.start_server(gateway.http, args.bind, args.port,
                                        limit=131072, backlog=512)
    gateway.log["requested_listen_backlog"] = 512
    ipc = asyncio.create_task(gateway.ipc())
    async with server:
        try:
            await ipc
        except (asyncio.IncompleteReadError, ConnectionResetError):
            if gateway.state != "complete":
                gateway.log["error"] = "runner disconnected before client verification"
                gateway.state = "failed"
                raise
        finally:
            gateway.persist()


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--socket", required=True)
    p.add_argument("--token-file", required=True)
    p.add_argument("--output", required=True)
    p.add_argument("--bind", default="127.0.0.1")
    p.add_argument("--port", type=int, default=8080)
    p.add_argument("--cpu", type=int, default=0)
    args = p.parse_args()
    if not 1 <= args.port <= 65535:
        p.error("invalid port")
    asyncio.run(main(args))
