# Resident signing benchmark v2

This is a Vault Transit-style signing SUBSET, not a production key service.
The original local replay remains available. Since 2026-12-11 the optional
HTTP path uses an Ubuntu x86 client and board CPU0 gateway; see
[network instructions](../network/README.md). No USB is required. Plain-HTTP
benchmark transport is not production TLS, attestation or full Vault support.

## Execution

Host and Master run on CPU0. A pool of 1..9 resident Worker enclaves is distributed
round-robin on CPU1..3, using the exclusive HSM lease and common energy scheduler.
Several Workers can share a core. There is no per-request enclave creation.
The pool is created once per round and shut down after all responses drain.

Host generates a deterministic offered-arrival schedule. `interval-us` is the
interval BETWEEN BURSTS, not between individual requests within a burst.
`burst=1` gives steady spaced arrivals; `interval-us=0` gives a saturation test.
The schedule never shifts to wait for prior responses. Backlog remains implicit
in request IDs; actual publication lateness is recorded. Because Host shares CPU0
with Master, this is NOT an independent external load generator.

Host -> private Master snapshot of UTM -> bounded EPM FIFO -> authorized TSR slot
-> Worker EPM signing -> TSR result -> Master identity check -> UTM -> Host.
Master rotates its starting Worker and selects free slots. This is a simple
round-robin/available-slot baseline, not a new energy-aware scheduling policy.
Each Worker sleeps through the existing WAIT_READY protocol when it has no work.
Master yields via a blocking OCALL; Host waits for a completion event or the next
arrival timer. There is no deliberate idle busy-poll loop or periodic Worker
OCALL. Final HSM completion notifications are committed before releasing leases.

`--mode async` (default) retains the original credit-based pipeline. `--mode sync`
now means independent synchronous Workers: at most one outstanding request per
Worker and at most `workers` globally. Each Host receipt opens a replacement
credit without waiting for other Workers. Master will not reuse that Worker's
home until the response mailbox returns from Host AND SM has reclaimed the slot.
No shared reserves are allowed. `--mode sync-wave` retains the old whole-wave
`sent == received` barrier for explicit historical-semantics comparisons.
This changes signing only, not SQLite Sync I/O or the common energy scheduler.
Both modes retain pool placement, cryptography, snapshots and TSR authorization.
The mailbox OCALL is a transport/notification handoff, NOT proof that an admitted
signature has finished. Workers sign through TSR and do not OCALL for each
signature. Receipt of the identified result completes a synchronous request.
Arrival plans never shift to wait; late requests stay in all-request statistics.

Revision `sign-sync-per-worker-v1-20261208` uses signing wire protocol 2: rebuild
Host, Master and Worker together. Old waveform measurements remain old Sync;
the new `sync-wave` preserves its semantics, not a byte-identical old executable.
After service, `sign_audit_sync` verifies every same-Worker dispatch follows the
previous Host receipt using mailbox exchange order. The request CSV appends
`dispatch_exchange,receipt_exchange,previous_id`. The `[sign-sync-proof]` log
shows a concrete independent refill if observed. This audit and signature
verification run outside the energy window; no per-request console tracing.

## Sync Baseline Study

Run from deploy after rebuilding. Start the external whole-board meter first:

```sh
sh ./run-sign-sync-baseline.sh /sign-service/per-worker-sync-v1-stage1 stage1 3
```

This runs one functional 2000-rps case, then old Sync/new Sync/Async at
1500 and 2000 rps, three repeats each: 19 runs, each 18000 requests, fixed
1500 MHz, burst 10, 256 bytes, three Workers, P95 <=100 ms. Evaluation ordering
rotates. All fixed controls use N/N/N driver flags and the common scheduler.
It stops on failure or absent refill proof, preserves outputs, and checks CPUs
and deployed hashes. Return the whole directory and original meter recording.
The functional case is separate, never pooled with the 18 evaluation rounds.

After reviewing stage 1, collect the new Sync's OWN training data:

```sh
sh ./run-sign-sync-baseline.sh /energy-calibration/per-worker-sync-v1 calibrate 3
```

This separate phase collects 60 rounds: four OPPs x five rates
(200/300/600/1500/2000) x three repeats, same 18000 requests. The first two
rates provide low-load anchors; 600/1500 cover evaluation targets; 2000 probes
saturation. Calibration uses N/Y/Y, progress capture and resident-idle recording
for the eventual algorithm's driver configuration. Its training rounds are NOT
held-out validation. No new Sync capacity/power/latency is inferred from Async.
Sync+algorithm is intentionally not enabled against the existing Async curves;
its 600/1500-rps evaluation must follow measured Sync calibration integration.

Local delivery tool (never deployed):

```sh
python tools/summarize-sign-sync-baseline.py RAW_DIR NEW_REPORT_DIR
```

Produces round/group tables, invariant checks, per-Worker continuation gaps,
input-phase 1s service-rate windows, source hashes and an energy-import template.
Capacity is reported only for >=3 contiguous, continuously backlogged windows
with completion-rate CV <=10%; otherwise it stays unavailable. This is an
explicit measurement filter, not a proof of asymptotic capacity. Frequency is
sampled evidence, not exact residency. Energy remains missing until a matched
external-meter manifest with exact boundaries, original meter SHA and alignment
evidence is supplied using `--energy-manifest`. Do not substitute prior power.

## Cryptography and security boundary

- Only `bench-sign`, key version 1, P-256/SHA-256, 0..1024 input bytes are accepted.
  Request IDs must be contiguous and strictly increasing within one session.
  Invalid batches fail closed and abort the session, not partially continue.
- Master first snapshots the entire bounded mailbox into EPM. Dispatch uses that
  copy only. Host cannot select a pointer, Worker identity or production key.
- This is an explicitly PUBLIC benchmark signing policy. There is no client
  authentication, ACL token, external authorization proof, attestation handshake,
  cross-restart anti-replay, key rotation, persistence or production provisioning.
  Host-supplied identities would NOT be sufficient for those features.
- Workers derive the signing key inside EPM from `get_sealing_key` with a fixed,
  versioned benchmark-specific domain and their enclave measurement. Identical
  Worker images on one sealing root derive the same key. Private material is
  never sent through UTM/TSR. Derivation buffers and the private key are wiped.
- The existing VisionFive2 platform explicitly marks its random source TEST ONLY.
  A securely provisioned, device-unique sealing root/verified boot has NOT been
  established by this change. Do not use real production secrets here.
- micro-ecc implements deterministic ECDSA; Host RNG fallback is disabled. This
  avoids untrusted signature nonces but omits random scalar blinding. No new
  side-channel-resistance claim is made. The unchanged library is tested against
  OpenSSL verification. Signatures are raw 32-byte r + 32-byte s, hex in CSV;
  they are NOT Vault's JSON/base64/DER response encoding.
- Inputs are visible to Host in this benchmark. It protects signing-key placement,
  not input confidentiality from the submitting Host. Public keys in results are
  not an attestation proof. Host verification is a correctness check, outside the
  timed window, not a substitute for trusted provisioning.
- SM enforces the existing slot owner, epoch, acquire/release and PMP transitions.
  Master binds results to saved request, Worker, batch and SM task identity.
  The nonzero slot digest is a protocol receipt, NOT a cryptographic MAC.

## Board commands

`--cpu-freq sweep` runs four separate fixed-frequency sessions in order:
375000, 500000, 750000 and 1500000 kHz. All workload options are forwarded;
`--rounds` applies to EACH frequency. Results are grouped under a unique
`sweep-*/freq-KHZ/sign-*` directory with sweep-status.csv. Every child uses
baseline driver flags OFF, its own markers/gaps, and restores frequency/driver
state. A failed session stops the sweep. Wait for `[sign-sweep] COMPLETE`, not
an intermediate child's COMPLETE, before stopping continuous meter capture.
Never run another benchmark concurrently with the sweep. Fixed order is useful
for characterization but not a substitute for randomized confirmatory trials.

Run from a deployed directory containing the updated runner, signing eapps,
matching `eyrie-rt`/`loader.bin`, and the normal isolation/frequency helpers.
Board module loading/isolation uses the board's existing privileged test shell.
Remote compilation does not need root and does not load a module on the build VM.

Smoke test first:

```sh
sh ./run-sign-service.sh --workers 3 --requests 30 --interval-us 100000 \
  --burst 1 --input-bytes 256 --rounds 1 --cpu-freq max --output /sign-service
```

Intermittent bursts (10 requests every 500 ms, 100 bursts per round):

```sh
sh ./run-sign-service.sh --mode async --workers 3 --requests 1000 --interval-us 500000 \
  --burst 10 --input-bytes 256 --rounds 3 --gap-seconds 5 \
  --cpu-freq ondemand-enclave --cpu-sample-ms 1000 --output /sign-service
```

Repeat the SAME workload with `--cpu-freq max`, `ondemand`, and supported fixed
values such as `750000`. `ondemand-enclave` reuses the existing opt-in helper to
load `lease_cpufreq=1 lease_wait_accounting=1 lease_idle_manage=1`; cleanup restores
the baseline driver and original CPUFreq settings. The shared frequency domain
still includes CPU0..3. No new DVFS algorithm or independently clocked cores is
implemented. Ordinary performance scripts retain their prior defaults.
Keep this adapter unchanged for comparisons. Reserve `ondemand-enclave-algo`
for new shared-domain frequency selection, and `ondemand-enclave-algo-schedule`
for that same algorithm plus new Worker scheduling. Both are planned, not
implemented. At each offered rate compare Sync vs Async using ordinary ondemand,
then keep Async fixed to compare policies. A fixed-frequency Async sweep is for
calibration and does not replace the Sync control.

For the 2x2 comparison, run the same command with each combination of
`--mode sync|async` and `--cpu-freq ondemand|ondemand-enclave`. Ordinary ondemand
uses the Linux governor without lease-load adaptation; Linux can still observe
Host/Master-side kernel activity. The signing wrapper explicitly reloads a
baseline driver with all three experimental switches OFF for max, fixed, and
ordinary ondemand, avoiding stale enabled switches from a prior session. All
reloads refuse busy modules; no forced unloading. Enclave-aware mode turns all
three ON. This is independent of the execution-mode switch. Primary energy
optimization comparisons should retain async on both sides.

`--sync-marker pulse` is now the default. Start external power recording BEFORE
the script and stop AFTER COMPLETE. Pre/post markers use the existing CPU0 pulse
generator, outside service windows, with settling gaps. `--sync-marker none`
disables them for smoke tests, but does not provide reliable meter alignment.
Deploy the v2 runner AND wrapper/helpers together; old binaries are rejected.

The wrapper makes unique run directories and never overwrites a previous result.
Failed runs retain `.log`/`.meta` diagnostics and return nonzero. It shares the
normal benchmark lock and refuses a pre-existing lock instead of stealing it.

## Evidence

- `rN.csv`: request ID, Worker, planned arrival, actual UTM publication, Host
  response, end-to-end latency INCLUDING backlog, arrival lateness, trusted
  accept/dispatch/sign-start/sign-finish/aggregate rdtime stamps, timebase,
  public key, raw signature, independent Host verification result.
- `rN.meta`: pass/fail, window endpoints in CLOCK_MONOTONIC_RAW, offered load,
  p50/p95/p99 (nearest-rank), Master/Host overhead and SM wait/switch counts.
  Also execution mode, submission policy, peak outstanding requests, nonempty
  submission exchanges, and lifecycle timestamps from setup through destruction.
  The lifecycle duration includes verification and output, unlike service time.
- `cpu-telemetry.csv`: raw existing four-core/shared-policy samples, with raw and
  Unix clock stamps. `rN-before-*`/`rN-after-*`: available lease/DVFS/idle snapshots.
- `artifacts.sha256`, `environment.log`, driver reload and frequency logs.
- `sync-markers.csv`: pre/post power-marker boundaries on the board clock, to
  align the external meter trace. This file did NOT exist in v1 signing runs.
- In enclave-aware mode: `lease-idle-events.csv`, `lease-idle-telemetry.csv`,
  `lease-dvfs-telemetry.csv`, and periodic `lease-wait-telemetry.csv`. Events carry
  wait endpoints and wake observations. Stats describe driver floors, not exact
  hardware frequency-transition timestamps. Baseline disabled accounting is not
  interpreted as zero actual wait time. Sampling itself has measurement overhead.

The service window starts before the first request and ends when Host receives
the last signature. It includes inter-arrival idle periods, excludes creation,
key derivation, shutdown, offline verification and CSV output. Startup/shutdown
SM counters and Master phase totals have a broader scope, explicitly diagnostic;
do not sum them into wall time. Signing tick differences include preemption, not
just on-CPU cryptography. Output verification after the window can cause a visible
power tail: exclude it from service energy. Before/after lease snapshots also
include setup/shutdown and may cross a counter epoch; do not blindly subtract.

External whole-board power needs separate recording and clock alignment. This
implementation records NO fabricated watts or joules. A 1-second frequency
sample cannot establish sub-millisecond transition behavior. Benchmark power
without a USB drive as in the intended board setup.

## Build and checks

The normal `rebuild-and-test.sh` stages `signing/`, builds both new eapps, links the
new crypto library into the existing runner and deploys the wrapper/README. It
does not change Sync/Async/Adaptive SQLite behavior or SM/driver/OS source.

Native protocol test (Linux, C/C++ compilers, OpenSSL development headers):

```sh
KEYSTONE_SDK_SOURCE=/path/to/keystone/sdk sh tests/check-sign-service.sh
```

This compiles the actual Master/Worker sources against a simulated slot/UTM
platform. It checks successful pooling, queue wrap, malformed/replayed requests,
post-snapshot UTM mutation, mismatched results, key failure and OpenSSL signature
interoperability. It does NOT test real PMP or the HSM event path.

`tests/sign-cross/CMakeLists.txt` supplies an isolated cross-build entry using
current SDK sources without rebuilding runtime or the entire OS. Configure it
with `KEYSTONE_SDK_SOURCE` and RISC-V C/C++ compiler paths, then build targets
`group-pmp-sign-master group-pmp-sign-worker group-pmp-test-runner`.
The GCC 12 runtime-curve-size warning exception is limited to the new vendor
curve target; existing benchmark compile flags are unchanged.
