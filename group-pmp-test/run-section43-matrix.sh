#!/bin/sh
# Local replay only. Named stages use disjoint output roots; explicit legacy
# rate lists still request both fixed references and three-way evaluation.
set -eu
cd "$(dirname "$0")"
[ "$#" -le 3 ] || exit 2
base=${1:-/sign-service/section43-matrix-v2-n18000}
rates=${2:-'100 200 400 600 1000 1200 1500 2000'}
supplement=${3:-250}
paper='100 200 400 600 800 1000 1100 1200 1300 1500 2000'
extra='300 500 700 900 1400 1600 1700 1800 1900'
stage=combined
case "$rates" in
  native) stage=native; rates="$paper $extra" ;;
  paper) stage=compare; rates=$paper ;;
  extra) stage=compare; rates=$extra; supplement=none ;;
  all) stage=compare; rates="$paper $extra" ;;
  refs) stage=fixed; rates='100 400 800 1100 1200 1300 1500 2000'; supplement=none ;;
  refs-full) stage=fixed; rates=$paper ;;
esac
case "$supplement" in 250|none) ;; *) echo 'Third argument: 250 (default) or none' >&2; exit 2 ;; esac
dry=${MATRIX_DRY_RUN:-0}
case "$dry" in 0|1) ;; *) exit 2 ;; esac
case "$base" in /*) ;; *) echo 'Absolute result root required' >&2; exit 2 ;; esac
case "$rates" in ''|*[!0-9\ ]*) exit 2 ;; esac
seen=' '
count=0
for rate in $rates; do
  case " $paper $extra " in *" $rate "*) ;; *) exit 2 ;; esac
  case "$seen" in *" $rate "*) echo 'Duplicate rate' >&2; exit 2 ;; esac
  seen="$seen$rate "
  count=$((count+1))
done
[ "$count" -gt 0 ] || exit 2
[ "$supplement" = none ] || count=$((count+1))
case "$stage" in native) groups=2 ;; compare) groups=8 ;; fixed) groups=4 ;; combined) groups=12 ;; esac
total=$((count * groups * 3))
completed=0
rate_index=0
export GROUP_PMP_SIGN_RECEIPT_TICKS=1
curve_sha=a2655cbc4ce459004ddd187f162c80512d6e6e2309dac5fbb3bcb55a6863eede
echo "[matrix] local stage=$stage rates=$count rounds=$total"
unset CALIBRATION_DRY_RUN SIGN_SERVICE_DRY_RUN CORE_ENERGY_DRY_RUN \
  GROUP_PMP_SIGN_SLOT_TRACE GROUP_PMP_SIGN_SCHEDULE \
  GROUP_PMP_SIGN_WAIT_DIAGNOSTICS GROUP_PMP_SQLITE_BLOCK_LATENCY \
  GROUP_PMP_SIGN_REQUEST_DVFS GROUP_PMP_POWER_CALIBRATION
[ "$dry" = 0 ] || export SIGN_SERVICE_DRY_RUN=1
[ -r ./run-sign-service.sh ] || { echo 'Enter the deployed benchmark directory' >&2; exit 1; }
check_cpus() {
  [ "$dry" = 1 ] || [ "$(cat /sys/devices/system/cpu/online)" = 0-3 ] || {
    echo 'CPU0-3 must be online; stop and inspect, do not remove locks blindly' >&2; exit 1;
  }
}
if [ "$dry" = 0 ]; then
  if [ "$stage" = native ]; then
    grep -aq 'sign-backlog-grid-w200-c1-b50-20261216' ./group-pmp-test-runner || { echo 'Deploy the grid Host runner for both batches' >&2; exit 1; }
  fi
  grep -aq 'sign-paper-response-energy-v2' ./group-pmp-test-runner
  for marker in sign-v2-interpolation-only-20261211 "$curve_sha" sign-sync-audit-v2-20261209 master-accept-to-host-receipt-v1; do
    grep -aq "$marker" ./group-pmp-test-runner || {
      echo "Rebuild and deploy the local grid runner: missing $marker" >&2; exit 1;
    }
  done
  [ ! -e "$base" ] || { echo 'Use a NEW output root; previous runs are preserved' >&2; exit 1; }
  mkdir -p "$base"
  if [ -r sign-source-revision.txt ]; then cp sign-source-revision.txt "$base/"; fi
  sha256sum group-pmp-test-runner group-pmp-sign-master.eapp_riscv \
    group-pmp-sign-worker.eapp_riscv eyrie-rt loader.bin run-sign-service.sh \
    prepare-enclave-power-mode.sh run-section43-matrix.sh > "$base/frozen-artifacts.sha256"
  printf '%s\n' 'experiment=local-sign-grid-20261214' 'requests_per_round=18000' \
    "stage=$stage" "expected_rounds=$total" "curve_sha256=$curve_sha" \
    'controller_revision=sign-v2-interpolation-only-20261211' \
    'workers=3;lanes=3;burst=10;input_bytes=256;rounds=3;window_ms=200' \
    "rates=$rates" 'deadlines_ms=50,100,200,400,800,1000;percentile=95' \
    "supplement_rate=$supplement;groups_per_rate=$groups" \
    'curve_training_rates=100..2000-step100;curve_ref_requests=18000' \
    'fixed_driver=N/Y/Y;async_native_driver=N/Y/Y;algo_driver=N/Y/Y;sync_native_driver=N/Y/Y' \
    'fixed_capture=fixed-v1;fixed_data_is_not_refitted_during_matrix' \
    'native_both=Linux-ondemand-with-matched-idle;no-floor-or-algorithm;evaluate-all-D-offline' \
    'startup=planned-initial-rate-model-energy-minimum;outside-calibration=skip;no-extrapolation' \
    'model_latency=scheduled-arrival-to-host-receipt;additional_latency=master-accept-to-host-receipt' \
    'preplay=per-round-four-OPP-predictions-with-timestamps-hashes-before-service' \
    'sync_preplay=not-available-without-independent-Sync-model;use-sync-incremental-for-Sync-DVFS' \
    'supplement_scope=250-rps-held-out-rate;not-new-message-content;no-model-refit' \
    'capacity-exceeded=highest-capacity-best-effort;not-slo-feasible' \
    'timeout=existing-cooperative-3600s-runner-guard-including-setup;not-a-new-service-only-hard-timeout' \
    'energy_scope=first-planned-arrival-through-final-correct-response' \
    'idle_reference=resident-workers-and-keys-ready;not-bare-board-idle' \
    'purpose=frozen-model-policy-validation-and-fixed-OPP-reference' > "$base/matrix-plan.meta"
  printf 'purpose,rate,case,mode,policy,deadline_ms,status\n' > "$base/cases.csv"
fi
run_case() {
  label=$1 mode=$2 slots=$3 policy=$4 capture=$5 limit_ms=$6
  check_cpus
  [ "$dry" = 1 ] || sha256sum -c "$base/frozen-artifacts.sha256" >/dev/null
  echo "[matrix] rate=$rate case=$label rounds=3 requests=18000 D_ms=$limit_ms completed=$completed/$total"
  predict_limits='50 100 200 400 800 1000'
  [ "$policy" != ondemand-enclave-algo ] || predict_limits=$limit_ms
  # This legacy matrix has Async calibration only; do not label it as a Sync forecast.
  [ "$mode" != sync ] || predict_limits=
  if sh ./run-sign-service.sh \
    --mode "$mode" --workers 3 --reserve-slots "$slots" \
    --arrival-profile constant --requests 18000 --interval-us "$interval" \
    --burst 10 --input-bytes 256 --rounds 3 --cpu-freq "$policy" \
    --calibration "$capture" --slo-deadline-ms "$limit_ms" --slo-percentile 95 \
    --predict-deadlines-ms "$predict_limits" \
    --dvfs-window-ms 200 --cpu-sample-ms 1000 --gap-seconds 5 \
    --sync-marker pulse --wait-diagnostics 0 --output "$case_root/$label"; then
    status=COMPLETE
  else
    status=FAILED
  fi
  if [ "$dry" = 0 ]; then
    if [ "$status" = COMPLETE ]; then
      set -- "$case_root/$label"/sign-*
      for n in 1 2 3; do
        if [ "$#" -ne 1 ] || ! grep -qx 'pass=1' "$1/r$n.meta" ||
           ! grep -qx 'network=0' "$1/r$n.meta" ||
           ! grep -qx "mode=$mode" "$1/r$n.meta" ||
           ! grep -qx 'lease_cpufreq=N' "$1/driver-enabled.txt" ||
           ! grep -qx 'lease_wait_accounting=Y' "$1/driver-enabled.txt" ||
           ! grep -qx 'lease_idle_manage=Y' "$1/driver-enabled.txt" ||
           ! [ "$(wc -l < "$1/r$n.csv")" -eq 18001 ] ||
           ! [ "$(wc -l < "$1/r$n-enclave-latency.csv")" -eq 18001 ]; then
          status=FAILED
          break
        fi
      done
    fi
    printf '%s,%s,%s,%s,%s,%s,%s\n' "$purpose" "$rate" "$label" "$mode" "$policy" "$limit_ms" "$status" >> "$base/cases.csv"
  fi
  [ "$status" = COMPLETE ] || { echo 'Preserve the failed directory and meter trace; batch stopped' >&2; exit 1; }
  check_cpus
  completed=$((completed+3))
  [ "$dry" = 1 ] || sleep 10
}
run_rate() {
  interval=$(( (10000000 + rate / 2) / rate ))
  if [ "$stage" = fixed ] || [ "$stage" = combined ]; then
    for khz in 375000 500000 750000 1500000; do
      run_case "async-fixed-$khz" async 1 "$khz" fixed 100
    done
  fi
  if [ "$stage" != fixed ]; then
    # The native governor never sees D. Rescore the same receipts at all six deadlines.
    if [ "$stage" = native ]; then
      if [ $((rate_index%2)) = 0 ]; then order='sync async'; else order='async sync'; fi
    else
      case $((rate_index%3)) in
        0) order='sync async algo' ;;
        1) order='async algo sync' ;;
        2) order='algo sync async' ;;
      esac
    fi
    for block in $order; do
      case "$block" in
        sync) run_case sync-native-ondemand sync 0 ondemand-enclave-idle off 100 ;;
        async) run_case async-native-ondemand-matched-idle async 1 ondemand-enclave-idle off 100 ;;
        algo)
          for deadline in 50 100 200 400 800 1000; do
            run_case "async-algo-p95-${deadline}ms" async 1 ondemand-enclave-algo off "$deadline"
          done ;;
      esac
    done
  fi
  rate_index=$((rate_index+1))
  echo "[matrix] RATE COMPLETE rate=$rate completed=$completed/$total"
}
purpose=matrix-policy-validation
for rate in $rates; do
  case_root="$base/rate-$rate"
  run_rate
done
if [ "$supplement" = 250 ]; then
  purpose=held-out-rate-validation
  rate=250
  case_root="$base/supplement-rate-250"
  run_rate
fi
[ "$completed" -eq "$total" ] || exit 1
echo "[matrix] COMPLETE rounds=$completed results=$base"
