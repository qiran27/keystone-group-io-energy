#!/bin/sh
set -eu
cd "$(dirname "$0")"
if [ "$#" -gt 3 ]; then
  echo "usage: $0 [/absolute/output-root] [workers:1..9] [phase-750-1000-750|constant-100|constant-400|constant-1000]" >&2
  exit 2
fi
root=${1:-/sign-service/calibrated-p95-energy-v1}
workers=${2:-3}
profile=${3:-phase-750-1000-750}
case "$profile" in
  phase-750-1000-750) requests=50000 interval=13333 ;;
  constant-100) profile=constant requests=6000 interval=100000 ;;
  constant-400) profile=constant requests=24000 interval=25000 ;;
  constant-1000) profile=constant requests=60000 interval=10000 ;;
  *) echo 'Unknown comparison arrival profile' >&2; exit 2 ;;
esac
case "$workers" in [1-9]) ;; *) echo 'Workers must be 1..9' >&2; exit 2 ;; esac
case "$root" in /*) ;; *) echo 'Output root must be absolute' >&2; exit 2 ;; esac
unset GROUP_PMP_SIGN_SLOT_TRACE GROUP_PMP_SIGN_WAIT_DIAGNOSTICS GROUP_PMP_SIGN_SCHEDULE
check_cpus() {
  [ "${SIGN_SERVICE_DRY_RUN:-0}" != 1 ] || return 0
  online=$(cat /sys/devices/system/cpu/online)
  [ "$online" = 0-3 ] || {
    echo "Online CPUs: $online; expected 0-3; stopping" >&2
    exit 1
  }
}
run_case() {
  mode=$1 slots=$2 policy=$3
  check_cpus
  sh ./run-sign-service.sh \
    --mode "$mode" --reserve-slots "$slots" --workers "$workers" \
    --arrival-profile "$profile" \
    --requests "$requests" --interval-us "$interval" --burst 10 --input-bytes 256 \
    --rounds 3 --cpu-freq "$policy" \
    --cpu-sample-ms 1000 --gap-seconds 5 --sync-marker pulse --wait-diagnostics 0 \
    --output "$root/${mode}-k${slots}-$policy"
  check_cpus
  if [ "$policy" != ondemand-enclave-algo ] && [ "${SIGN_SERVICE_DRY_RUN:-0}" != 1 ]; then sleep 10; fi
}
run_case sync 0 ondemand
run_case async auto ondemand
run_case async auto ondemand-enclave-algo
