# HTTP Signing and Measured Interpolation

Revision: `sign-http-v1-20261211`; controller: `sign-v2-interpolation-only-20261211`.

## Scope

HTTP/1.1 keep-alive is used over TCP. Vault Transit exposes HTTP signing APIs:
https://developer.hashicorp.com/vault/api-docs/secret/transit . This is a small
benchmark subset, not complete Vault compatibility. This initial implementation
is **plain HTTP on an isolated test LAN**, not production HTTPS or attestation.
AWS KMS requires TLS (https://docs.aws.amazon.com/kms/latest/APIReference/Welcome.html);
do not describe this benchmark as equivalent transport security.

```
Ubuntu x86 open-loop client -> HTTP gateway on board CPU0
    -> private Unix socket -> existing Host -> Master UTM
    -> Master snapshot/check/dispatch -> TSR home/reserve -> Worker ECDSA
    -> Master -> Host -> gateway -> HTTP response -> client
```

Workers sign actual transmitted messages with ECDSA P-256/SHA-256 and retain
private keys in EPM. The gateway does not sign. The existing per-Worker Sync
admission and Async reserve-slot protocol are preserved. The HTTP connection
pool is not the enclave admission window. Gateway parsing/JSON/IPC, Ethernet
and bounded 1-ms Host IPC polling are included in board measurements. They may
become bottlenecks and must be characterized, not attributed to enclave signing.

Client is Python source, **not a RISC-V binary**. Ubuntu's native cryptography
package independently verifies raw r/s signatures after all responses return.
The shipped h11 0.16.0 is pure Python under its included MIT license. Both the
board and client need Python >=3.9; only the client needs cryptography.

## Build and Installation

Rebuild/deploy Host and existing signing images through the normal RISC-V
project build. `rebuild-and-test.sh` copies the gateway, vendor parser and
launch scripts into `deploy/`. No SM, driver, kernel or scheduler change is
needed for this transport/model change. On the board check:

```sh
cd /deploy
grep -aq sign-http-v1-20261211 ./group-pmp-test-runner
grep -aq sign-v2-interpolation-only-20261211 ./group-pmp-test-runner
python3 -c 'import asyncio, socket, time; assert hasattr(time,"CLOCK_MONOTONIC_RAW")'
```

The standalone `deploy-client/` directory contains the launcher, client,
shared protocol helper, h11 runtime/license, README and SHA256SUMS. Generate
it with `sh ./package-sign-client.sh`; `rebuild-and-test.sh` also refreshes it.
Deploy this whole directory to Ubuntu x86_64. It contains no board binary or
gateway. On the Ubuntu client, from `deploy-client/`:

```sh
sudo apt-get update
sudo apt-get install -y python3 python3-cryptography
uname -m
sha256sum -c SHA256SUMS
```

The board is **192.168.0.236**; the Ubuntu x86 client is **192.168.0.233**.
These are different from the build VM's SSH address. Ensure
TCP8080 is reachable on the isolated test LAN. Keep the power meter running
through pre/post synchronization pulses. Keep Ethernet and peripheral setup
identical for all groups; old no-network idle power is not reusable.

## Complete Calibration Commands

The following public token is only an example for an isolated benchmark.
Replace it identically on both machines; never use it for production secrets.
Start the client first. It waits for each board round automatically.

Ubuntu client (from the directory containing the launcher and network/):

```sh
(
  set -eu
  BOARD_IP=192.168.0.236
  umask 077
  printf '%s\n' 'isolated-sign-benchmark-20261211-change-me' > /tmp/sign-http.token
  sh ./run-sign-network-client.sh \
    --url "http://$BOARD_IP:8080" --token-file /tmp/sign-http.token \
    --output "$HOME/sign-http-client-w3-n18000" \
    --cases 252 --connections 256 --trust-benchmark-key
)
```

Board (from /deploy, second terminal/serial):

```sh
(
  set -eu
  unset NETWORK_CALIBRATION_DRY_RUN CALIBRATION_DRY_RUN SIGN_SERVICE_DRY_RUN \
    CORE_ENERGY_DRY_RUN GROUP_PMP_SIGN_SLOT_TRACE GROUP_PMP_SIGN_SCHEDULE \
    GROUP_PMP_SIGN_WAIT_DIAGNOSTICS GROUP_PMP_SQLITE_BLOCK_LATENCY \
    GROUP_PMP_SIGN_REQUEST_DVFS GROUP_PMP_POWER_CALIBRATION GROUP_PMP_SIGN_SYNC_MODEL
  BOARD_IP=192.168.0.236
  umask 077
  printf '%s\n' 'isolated-sign-benchmark-20261211-change-me' > /tmp/sign-http.token
  grep -aq sign-http-v1-20261211 ./group-pmp-test-runner
  sh ./run-sign-network-calibration.sh \
    /energy-calibration/sign-http-w3-n18000 "$BOARD_IP" /tmp/sign-http.token 3 all
)
```

All = 20 arrival rates (100 through 2000, step100) x4 OPPsx3 repeats =240
curve rounds, plus 4000rps x4 OPPsx3 repeats =12 capacity probes. Total252.
Each round: 3 lanes/one Worker per lane, K1, 18000 requests, 256-byte input,
burst10, P95, D100ms, W200ms, fixed375/500/750/1500MHz, N/Y/Y driver flags.
Every round includes15s resident idle before the service window.
`curve` stage alone requires240 client cases; `capacity` requires12.
One-repeat `all` uses84 cases and is a preliminary run only; freezing requires
at least3 measured repeats. If4000rps does not saturate actual server ingress,
capacity remains uncalibrated; never substitute4000 as the capacity estimate.

## Data and Measurement Meaning

- Client `client.json` and `requests.csv`: input configuration, all scheduled/
  sent/full-response timestamps, send lateness, signatures, verification, SLO.
- Board original logs/meta/telemetry plus `r1-http.json`, network receipts,
  network progress, calibration progress, resident idle and power pulses.
- External meter original recording is still required. No software power
  constants or fake values are used to generate new coefficients.
- Producer releases requests independently of completion. Requests waiting
  for one of256 connections remain in a client queue; this delay is included
  in latency. Report send lateness: do not call planned arrival rate the actual
  server ingress rate. All failures abort the round, rather than silently
  retrying or dropping slow requests.
- Latency is client scheduled arrival to full HTTP response on the SAME clock.
  Board energy is the entire service window mapped onto board raw time, from
  first planned arrival to the last client receipt. Client energy is excluded.
  Four-timestamp/min-RTT alignment records uncertainty (reject>10ms); asymmetric
  network delay/clock drift remain measurement limitations. FINISH receipts,
  offline client verification, CSV writing and destruction are outside it.
- Receipt batches every50ms carry a watermark. Deadline feedback advances only
  to that watermark, not to the current board time without delivery evidence.
- Endpoint tokens stop accidental cross-session requests but are visible on
  HTTP. `--trust-benchmark-key` explicitly trusts the first returned test key;
  it does not authenticate the board. `--public-key-hex` pins a known key.
  Production needs authenticated TLS, attestation and real authorization.

## Model Freeze and Evaluation

Return BOTH board and client trees plus original meter capture. Local-only
`tools/build-sign-network-model.py` accepts independently aligned energy CSV:
`round_id,energy_j,quality,meter_sha256,begin_raw_ns,end_raw_ns`.
IDs use the gateway/client hex round_id; quality=`aligned`; times are board
raw ns, identical to the service window. It validates all80 points, at least3
rounds, actual client verification and separate saturated capacity traces.
Run locally, not during board measurements:

```sh
python3 tools/build-sign-network-model.py \
  --board BOARD_RESULTS --client CLIENT_RESULTS \
  --energy aligned-energy.csv --output NEW_MODEL_DIRECTORY
```

Generated `network-model.csv` is separate from both legacy Async built-ins and
Sync's local `sync-model.csv`. No network model is fabricated or pre-shipped.
After genuine calibration, use `--http-bind`, `--network-token-file` and
`--network-model /deploy/network-model.csv` together with
`--cpu-freq ondemand-enclave-algo`. Fixed/native network controls need no model.
For Sync+algorithm obtain an independent Sync network model; never reuse Async.

Interpolation requires two measured stable anchors (or an exact measured point)
for the same OPP. It never extrapolates below100/above2000 or over a missing
stable bracket. OPPs exceeding measured capacity remain infeasible even if
overload data were collected at that rate. If none is feasible the controller
uses the fastest capacity OPP best effort, records infeasibility, and does not
claim an interpolated prediction or guaranteed deadline. This is not Linux
ondemand taking over. SQLite and common scheduler are unchanged.

Calibration is not a savings experiment. Subsequent independent Sync fixed /
Async fixed or native / Async algorithm evaluation is required to report gains.
