# Calibrated Shared-Domain Energy Control

Current revision: measured interpolation only, 2026-12-11.
Required binary revision: `sign-v2-interpolation-only-20261211`.
Policy/trace names remain `sign-paper-response-energy-v2` / `sign-paper-curves-v2`.

## Current Frozen Signing Controller

The former extrapolating v2 is superseded. Local ECDSA replay now uses
`sign-local-async-grid-20261214`: 100..2000 step 100 with actual rounded
periods, 80 measured combinations, 29 below frozen capacity. 250 rps is
held out. Model P95 uses scheduled arrival through Host receipt. The local
matrix also records Master acceptance through Host receipt separately using
rdtime; this second clock is not fitted from the historical requests.
Local calibration is NEVER used by the HTTP algorithm path.
HTTP requires a newly measured --network-model with100..2000 step100 anchors,
four OPPs, >=3 rounds each and independent saturated capacity evidence. See
../network/README.md for complete two-machine commands and trust limitations.
Same request bytes, burst, percentile, window and reference work must match;
runtime topology uses the unscaled three-Worker reference.

Inside stable coverage, use exact points or linear interpolation of response
quantile, mean power and whole-window duration. No endpoint extrapolation or
drain residual inference remains. Exclude anchors at/above measured capacity.
Missing stable brackets are unsupported, even within the planned grid. Legacy
extrapolation CSV enum values remain readable but are not produced by new code.

For lambda < capacity and predicted quantile <= D, minimize predicted Pbar*T.
All-capacity saturation selects the fastest OPP best effort and records
infeasibility. Low rates may use 375 MHz if the response constraint also passes;
having enough throughput does not itself guarantee a percentile deadline.
Absent/mismatched/invalid calibration remains explicitly unsupported.

Startup evaluates the declared initial rate and deadline with this SAME model,
then applies its selected OPP before the first planned arrival. No future
completion observations are used. Unknown or infeasible startup conditions
explicitly select fastest best effort, not a guarantee. Released-arrival
estimation, deadline-cohort protection, two-decision confirmation for energy-only
changes, and idle/drain holds remain. A read-only --sign-predict entry saves
per-round forecasts before replay; fixed/native policies do not use it to
control frequency. Its snapshots expose model assumptions and are not measurements.
No SQLite, SM, driver or common-scheduler changes. Interpolation is not proof
of stability, SLO satisfaction or savings. Client response records and board
external-meter integration decide these. Client receipts/watermarks drive HTTP
feedback; offline client verification is outside the board service window.

The remaining sections describe the superseded 2026-12-02 implementation for
historical context. Its risk table, online learner and drain selector are NOT
the current signing controller.

## Historical Model (Inactive)

Historical r6 decisions/results remain in version-records.
The public selector is still `--cpu-freq ondemand-enclave-algo`.
It uses Host userspace CPUFreq control over policy0 (CPU0..3), not a new Linux
governor or per-core frequency control. Restoration returns to ondemand.

## Objectives and Controls

- Signing: minimize whole-board service-window energy subject to P95 <= 100 ms.
  Equivalently, at least ceil(0.95*N) of all N requests return within 100 ms.
  Equality is timely; nearest-rank P95 is used. Start at planned arrival, not
  admission. Complete all requests, including late ones. Signature verification,
  result export and enclave teardown are outside the energy window.
- SQLite: minimize whole-batch energy only. There is no response deadline,
  throughput floor or slowdown constraint. Correctness/security still apply.
  Use the paper's full-window P/X selection, one fixed OPP per workload.
- Both retain three controls: Sync+ondemand, Async+ondemand, Async+algo.
  All use common-energy-sched-v2. Native controls keep N/N/N driver flags;
  algo uses N/Y/Y (frequency floor off, accounting and idle management on).
  These experiments measure the algorithm plus that idle/accounting difference,
  not an isolated frequency-policy effect. No scheduler/SM/driver ABI changed.

## Measured Priors

`measured-energy-priors.h` is reproducibly generated from the meter-aligned
2026-12-01 calibration summary. Four fixed OPPs, three lanes, one Worker/lane.
Signing uses median saturated capacity and median busy/resident-idle board power.
All runtime Worker counts use the SAME unscaled three-Worker initial priors.
Actual admitted-service observations can update capacity; Worker count alone
does not multiply or divide the seed, power, arrival rate or global backlog.
SQLite now uses `host/sqlite-batch-energy-priors.h`, independently generated from
paired whole-window energy/time/bytes. Its unit is effective bytes/s, not busy-only
capacity, 4096-byte request units or signatures/s. Historical SQLite busy profiles
in the signing header no longer drive SQLite decisions.
SQLite idle power was not measured and is not used for nonempty finite work.

Other Worker/lane counts remain supported: initial capacity scales by active
lanes, NOT number of Workers. Board power is not multiplied/divided by core count.
These are transferred estimates, not measured calibrations for those topologies.
The previous admitted, queued, settled-OPP capacity learner remains active.
Power is offline calibration, not an online CPU-utilization power measurement.

## Signing Decisions

Let A/G/C be arrived/admitted/received counts and Q=A-C. Arrival includes requests
waiting for admission. Every 200 ms, consider four OPPs and update
arrival/completion rates and deadline-cohort feedback. At request deadline
a_i+100 ms count it once as late if no receipt exists or c_i>a_i+100 ms.
Out-of-order delivery and later completion never erase or double-count a miss.
No deadline cohort means unknown feedback, not a zero miss ratio.

`sign-conditional-slo-energy-v3` replaces the age-plus-work forecast with the
paper's empirical conditional miss probability, estimated at D=100 ms:

    phat_k(D | lambda,Q) = late_outcomes / outcomes
    feasible_k = supported_k AND mu_k >= lambda AND phat_k <= 0.05

`tools/build-sign-risk-model.py` reconstructs A/C and Q from verified fixed-OPP
request records. Open-input features are the preceding 200 ms arrival rate and
backlog at the decision; labels are requests whose deadlines expire in the NEXT
200 ms window. Closed input uses remaining requests' deadline outcomes, with
separate cells and no arrival-capacity gate. Equality is timely. No future
receipt is used as a feature. Training never uses held-out or dynamic runs.
The fixed D means counts are the empirical CDF at D, not a parametric CDF fit.

As requested on 2026-12-02, all runtime Worker/reserve configurations query one
reference context: three Workers, three lanes, one reserve/lane (signature 21).
Runtime Workers/reserves are NOT changed. Actual input bytes, burst and OPP match
exactly. Rates and queues remain actual global values, not per-Worker normalized
values. This is explicit reference-model transfer, not target-topology evidence.
Positive arrival-rate bins are centred at multiples of 100 requests/s; queue
bins are 0, 1, 2..3, 4..7, etc. No cross-bin/topology interpolation. At least
200 outcomes, 10 windows and two distinct runs are required. These engineering
support thresholds do not establish statistical confidence: windows correlate,
especially during drain, and mixed-frequency history may differ from fixed OPP.
Missing/sparse cells are UNKNOWN, not zero misses. Capacity learning cannot
turn unknown latency cells into feasible ones. The initial table has only
three-Worker evidence; nine-Worker operation may use it without a topology-only
fallback, but unknown rate/queue states still fall back. Metadata reports the
reference context, actual context and transferred scope. No fabricated PDF data
is used, and no observed target-topology SLO guarantee follows from this transfer.

The raw arrival and completion rates use the SAME actual window, so
deltaQ = W*(lambda-x); no EWMA breaks this identity. With horizon H=1 s,

    B_k = (Q + lambda*H) / mu_k
    Ehat_k = Pbusy_k*B_k + Pidle_k*max(0,H-B_k) + switching_cost

In drain, use Q*Pbusy_k/mu_k plus switching cost. Select the cheapest predicted
feasible OPP. No feasible OPP selects the highest estimated capacity and records
predicted infeasibility; it does not drop work or claim the SLO is satisfied.
Actual cohort miss ratio >=5% blocks downshifts and raises when backlog is not
shrinking; shrinking backlog may retain the current feasible OPP. Queue growth blocks a
downshift. Ordinary changes retain 400 ms residency and a small energy margin;
deadline/capacity failure can raise sooner. Empty quiet periods can lower frequency.
Startup uses the highest-capacity OPP because no in-run feedback exists yet.
This is receding-window energy selection, not proof of a globally optimal
frequency sequence or of empirical P95 feasibility on unseen workloads.

Use `run-sign-conditional-calibration.sh ROOT 3 ROUNDS 'RATES'` for reference
fixed-OPP training (Async, one reserve/lane, N/Y/Y, 60s arrivals, four OPPs).
Defaults are three Workers, three rounds and 1000 requests/s. Other Worker
counts are rejected by this helper and by the offline reference-table builder.
The lower-level generic recorder remains available for independent diagnostics;
its non-reference data must not be relabeled or pooled into reference training.
Training does not enable the controller. Build the table locally with the Python tool's
`--output signing/measured-sign-risk.h --report PATH`, rebuild and validate on
new runs. New measurements do not automatically update the compiled risk table:
ingest and rebuild before evaluation. The existing table has no intentional
1000rps reference sweep; collecting it is the next targeted step, not a guarantee
that every queue bin encountered by every Worker count will become supported.

## SQLite Paper Model and Reporting

For a known asynchronous batch B, T_k=B/X_k and Ehat_k=Pbar_k*T_k. Paper Eq. (11)
selects argmin(Pbar_k/X_k) over all four fixed OPPs. Select before the measured
task and hold through completion. No request queue prediction, online throughput
learning, switching-margin or latency constraint remains in this controller.
Pbar is whole-board average power, including CPU0 Host work and storage; adding
P0 again would double-count it. Eq. (12)'s throughput gain versus power gain is
already exactly represented by this objective, not an additional rule.

`tools/build-sqlite-batch-priors.py` uses 96 measured windows: eight workloads,
four OPPs, three repetitions. Pbar=sum(E)/sum(T), X=sum(B)/sum(T), so Pbar/X is
sum(E)/sum(B). These are paired, time-weighted whole-window coefficients; do not
divide independent medians or substitute the paper's simulated results. Power
uses approximate software-pulse alignment. Seven runs have frequency sample
coverage gaps, retained explicitly in the plan; missing samples are not proof
of constant residency. The table is three lanes / one Worker each, cold,
AES-ECB-128, 500 MB. Other topology/cache/cipher/size configurations are labeled
`profile_matched=0` and `coefficient_scope=transferred-estimate`, without inventing
linear Worker speedup. These tests run, but require matched calibration before
claiming optimum selection for that configuration.

Each workload exports `sqlite-dvfs-*.meta`, a bounded observed-frequency/progress
trace, and a four-row `*-plan.csv` containing Pbar, X, predicted time, energy,
selection and sample-quality counts. Predictions are not measured energy. The
current measured profiles select 1500 MHz by P/X, not an unconditional max rule.
The old r6 UTM progress ABI marker remains unchanged because its layout is unchanged;
the controller and wrapper require `sqlite-paper-energy-v1` to reject stale binaries.

Signing metadata records P95, on-time fraction, `slo_met`, and correctness `pass`
separately for all three groups. A correct but infeasible run is retained and
reported, not aborted before collecting the other controls. Controller traces
are bounded to 8192 decisions, exported after service, with explicit dropped count.
SQLite metadata states `slo_enabled=0`, workload/profile and calibration provenance.
Board validation, external-meter energy, and actual SLO results are still needed;
local tests and a favorable estimated score do not establish measured savings.
