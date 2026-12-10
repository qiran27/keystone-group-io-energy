#!/bin/sh
# Diagnostics only: keep the production submission and frequency rules intact.
set -eu
cd "$(dirname "$0")"
[ "$#" -le 1 ] || { echo "usage: $0 [new-output-root]" >&2; exit 2; }
root=${1:-/sign-service/sync-handoff-v2}
case "$root" in /*) ;; *) echo 'Use an absolute output directory' >&2; exit 2 ;; esac
dry=${SYNC_HANDOFF_DRY_RUN:-0}
case "$dry" in 0|1) ;; *) exit 2 ;; esac
unset SYNC_INCREMENTAL_DRY_RUN SYNC_BASELINE_DRY_RUN CALIBRATION_DRY_RUN \
  SIGN_SERVICE_DRY_RUN CORE_ENERGY_DRY_RUN GROUP_PMP_SIGN_SLOT_TRACE \
  GROUP_PMP_SIGN_SCHEDULE GROUP_PMP_SIGN_WAIT_DIAGNOSTICS \
  GROUP_PMP_SQLITE_BLOCK_LATENCY GROUP_PMP_SIGN_REQUEST_DVFS \
  GROUP_PMP_POWER_CALIBRATION GROUP_PMP_SIGN_SYNC_MODEL
[ "$dry" != 1 ] || export SIGN_SERVICE_DRY_RUN=1
check_cpus() {
  [ "$dry" != 1 ] || return 0
  online=$(cat /sys/devices/system/cpu/online)
  [ "$online" = 0-3 ] || { echo "Online CPUs: $online; stop and recover" >&2; exit 1; }
}
if [ "$dry" != 1 ]; then
  [ ! -e "$root" ] || { echo "Preserve existing data; choose a new directory: $root" >&2; exit 1; }
  check_cpus
  for revision in sign-sync-audit-v2-20261209 sign-sync-handoff-trace-v1-20261209; do
    grep -aq "$revision" ./group-pmp-test-runner || {
      echo "Rebuild/deploy Host and signing Eapps: missing $revision" >&2; exit 1;
    }
  done
  mkdir -p "$root"
  sha256sum group-pmp-test-runner group-pmp-sign-master.eapp_riscv \
    group-pmp-sign-worker.eapp_riscv run-sign-service.sh run-sign-sync-handoff.sh > "$root/artifacts.sha256"
  if [ -r sign-source-revision.txt ]; then cp sign-source-revision.txt "$root/"; fi
  printf '%s\n' 'experiment=sync-handoff-v2-20261209' 'diagnostic_only=1' \
    'energy_comparison_eligible=0' 'capacity_training_eligible=0' \
    'cases=600rps@750MHz,1500rps@1500MHz,2000rps@1500MHz' \
    'work=3 Workers; K0; 4000 requests per case; 256 bytes; burst10; every16' \
    'scope=partial-response/Host-receipt/ACK/next-dispatch; no artificial Worker delay' \
    'no_witness=not_observed, not a correctness failure; never freeze on diagnostic timing' \
    > "$root/measurement-scope.txt"
fi
completed=0
for point in 600:750000 1500:1500000 2000:1500000; do
  rate=${point%:*}; freq=${point#*:}; interval=$(((10000000+rate/2)/rate))
  out="$root/rate-$rate-fixed$freq"
  check_cpus
  echo "[sync-handoff] $((completed+1))/3 rate=$rate fixed_khz=$freq diagnostic-only"
  set -- --mode sync --workers 3 --reserve-slots 0 --arrival-profile constant \
    --requests 4000 --interval-us "$interval" --burst 10 --input-bytes 256 --rounds 1 \
    --cpu-freq "$freq" --calibration off --slo-deadline-ms 100 --slo-percentile 95 \
    --dvfs-window-ms 200 --cpu-sample-ms 1000 --gap-seconds 5 --sync-marker none \
    --wait-diagnostics 16 --output "$out"
  if [ "$dry" = 1 ]; then
    sh ./run-sign-service.sh "$@"
  else
    sha256sum -c "$root/artifacts.sha256" >/dev/null
    mkdir -p "$out"
    if sh ./run-sign-service.sh "$@" > "$out/console.log" 2>&1; then
      cat "$out/console.log"
    else
      cat "$out/console.log" >&2
      echo "Stopped; retain failed round: $out" >&2; exit 1
    fi
    set -- "$out"/sign-*/r1.meta
    [ "$#" = 1 ] && [ -f "$1" ] || exit 1
    meta=$1
    for expected in pass=1 sync_invariants_pass=1 sync_audit_revision=sign-sync-audit-v2-20261209 \
      sync_handoff_trace=sign-sync-handoff-trace-v1-20261209 sync_handoff_host_dropped=0; do
      grep -qx "$expected" "$meta" || { echo "Missing trace evidence: $expected ($meta)" >&2; exit 1; }
    done
    awk -F, 'NR>1 && ($5!=0 || $6!=1) {bad=1} END {exit (NR<2 || bad)}' \
      "${meta%.meta}-wait-app-status.csv" || { echo 'Incomplete/dropped enclave trace' >&2; exit 1; }
    check_cpus
    sleep 10
  fi
  completed=$((completed+1))
done
echo "[sync-handoff] COMPLETE $completed/3: $root"
echo 'Return the entire directory including request CSV, sync-host, wait-app, wait-clock and driver traces.'
echo 'No artificial imbalance; no witness is a valid observation. Do not use diagnostic timing or energy to freeze the model.'
