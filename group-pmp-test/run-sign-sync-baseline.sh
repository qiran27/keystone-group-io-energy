#!/bin/sh
set -eu
cd "$(dirname "$0")"
root=${1:-/sign-service/per-worker-sync-v1}
stage=${2:-stage1}
rounds=${3:-3}
[ "$#" -le 3 ] || exit 2
case "$root" in /*) ;; *) echo 'Use an absolute output path' >&2; exit 2 ;; esac
case "$stage" in stage1|calibrate) ;; *) echo 'Stage must be stage1 or calibrate' >&2; exit 2 ;; esac
case "$rounds" in 1|2|3) ;; *) echo 'Use 1..3 repeats; paper defaults to 3' >&2; exit 2 ;; esac
dry=${SYNC_BASELINE_DRY_RUN:-0}
case "$dry" in 0|1) ;; *) echo 'SYNC_BASELINE_DRY_RUN must be 0 or 1' >&2; exit 2 ;; esac
unset CALIBRATION_DRY_RUN SIGN_SERVICE_DRY_RUN CORE_ENERGY_DRY_RUN \
  GROUP_PMP_SIGN_SLOT_TRACE GROUP_PMP_SIGN_SCHEDULE \
  GROUP_PMP_SIGN_WAIT_DIAGNOSTICS GROUP_PMP_SQLITE_BLOCK_LATENCY \
  GROUP_PMP_SIGN_REQUEST_DVFS GROUP_PMP_POWER_CALIBRATION
[ "$dry" != 1 ] || export SIGN_SERVICE_DRY_RUN=1

check_cpus() {
  [ "$dry" != 1 ] || return 0
  online=$(cat /sys/devices/system/cpu/online)
  [ "$online" = 0-3 ] || { echo "Unexpected online CPUs: $online; stop and recover" >&2; exit 1; }
}
if [ "$dry" != 1 ]; then
  [ ! -e "$root" ] || { echo "Preserve existing results; choose a new directory: $root" >&2; exit 1; }
  grep -aq 'sign-sync-per-worker-v1-20261208' ./group-pmp-test-runner || {
    echo 'Rebuild/deploy runner + signing Master + signing Worker (protocol v2)' >&2; exit 1;
  }
  mkdir -p "$root"
  sha256sum group-pmp-test-runner group-pmp-sign-master.eapp_riscv \
    group-pmp-sign-worker.eapp_riscv run-sign-service.sh run-sign-sync-baseline.sh > "$root/artifacts.sha256"
  if [ -r sign-source-revision.txt ]; then cp sign-source-revision.txt "$root/"; fi
  printf 'case_id,purpose,rate_rps,interval_us,frequency_khz,mode,reserves,repeat,driver_flags,output\n' > "$root/test-plan.csv"
  printf 'case_id,status\n' > "$root/status.csv"
  printf '%s\n' 'service_window=first-planned-arrival-to-last-correct-Host-response' \
    'power=external-whole-board-meter-required' 'verify-and-export=outside-service-window' \
    'scheduler=common-energy-sched-v2; unchanged' 'protocol=2; legacy-wave-semantics-retained' \
    'source_commit=see-sign-source-revision.txt-or-UNAVAILABLE; artifacts.sha256-is-authoritative-for-deployment' \
    'stage1=proof plus fixed1500 comparisons; calibration is separate training, NOT validation' > "$root/measurement-scope.txt"
fi

completed=0
run_case() {
  purpose=$1 rate=$2 freq=$3 mode=$4 repeat=$5
  slots=0
  [ "$mode" != async ] || slots=1
  calibration=off flags=N/N/N
  [ "$purpose" != training ] || { calibration=fixed; flags=N/Y/Y; }
  interval=$(((10000000 + rate / 2) / rate))
  id="$purpose/rate-$rate-fixed$freq/repeat-$repeat/$mode"
  out="$root/$id"
  check_cpus
  echo "[sync-baseline] $id requests=18000 workers=3 driver=$flags"
  if [ "$dry" != 1 ]; then
    sha256sum -c "$root/artifacts.sha256" > /dev/null
    mkdir -p "$out"
    printf '%s,%s,%s,%s,%s,%s,%s,%s,%s,%s\n' "$id" "$purpose" "$rate" "$interval" "$freq" "$mode" "$slots" "$repeat" "$flags" "$out" >> "$root/test-plan.csv"
  fi
  set -- --mode "$mode" --workers 3 --reserve-slots "$slots" \
    --arrival-profile constant --requests 18000 --interval-us "$interval" --burst 10 \
    --input-bytes 256 --rounds 1 --cpu-freq "$freq" --calibration "$calibration" \
    --slo-deadline-ms 100 --slo-percentile 95 --dvfs-window-ms 200 \
    --cpu-sample-ms 1000 --gap-seconds 5 --sync-marker pulse --wait-diagnostics 0 --output "$out"
  if [ "$dry" = 1 ]; then
    sh ./run-sign-service.sh "$@"
  else
    if sh ./run-sign-service.sh "$@" > "$out/console.log" 2>&1; then
      cat "$out/console.log"
      printf '%s,COMPLETE\n' "$id" >> "$root/status.csv"
    else
      cat "$out/console.log" >&2
      printf '%s,FAILED\n' "$id" >> "$root/status.csv"
      echo "Stopped; retain all files: $out" >&2
      exit 1
    fi
    if [ "$mode" = sync ]; then
      set -- "$out"/sign-*/r1.meta
      [ "$#" = 1 ] && grep -qx 'sync_invariants_pass=1' "$1" || {
        echo 'Missing per-worker Sync invariant evidence' >&2; exit 1;
      }
      if [ "$purpose" = functional ]; then
        grep -qx 'sync_independent_refill_observed=1' "$1" || {
          echo 'Correctness passed but no independent refill witness. Return this run before performance interpretation.' >&2; exit 1;
        }
        grep '^\[sign-sync-proof\]' "$out"/sign-*/r1.log > "$root/refill-proof.log"
        cat "$root/refill-proof.log"
      fi
    fi
    check_cpus
    sleep 10
  fi
  completed=$((completed+1))
  echo "[sync-baseline] completed=$completed"
}

if [ "$stage" = stage1 ]; then
  run_case functional 2000 1500000 sync 1
  for rate in 1500 2000; do
    repeat=1
    while [ "$repeat" -le "$rounds" ]; do
      case "$repeat" in
        1) order='sync-wave sync async' ;;
        2) order='sync async sync-wave' ;;
        3) order='async sync-wave sync' ;;
      esac
      for mode in $order; do run_case evaluation "$rate" 1500000 "$mode" "$repeat"; done
      repeat=$((repeat+1))
    done
  done
else
  # Two low-load anchors plus evaluation rates and a saturation probe.
  # These training runs must never be relabeled as held-out DVFS evaluation.
  for rate in 200 300 600 1500 2000; do
    repeat=1
    while [ "$repeat" -le "$rounds" ]; do
      freqs='375000 500000 750000 1500000'
      [ "$repeat" != 2 ] || freqs='1500000 750000 500000 375000'
      for freq in $freqs; do run_case training "$rate" "$freq" sync "$repeat"; done
      repeat=$((repeat+1))
    done
  done
fi
echo "[sync-baseline] COMPLETE stage=$stage rounds=$completed root=$root"
echo 'Return this directory AND original external-meter recording. Do not substitute model power for measured energy.'
echo 'Sync+algorithm evaluation requires its OWN calibrated curves; current Async curves are not Sync evidence.'
