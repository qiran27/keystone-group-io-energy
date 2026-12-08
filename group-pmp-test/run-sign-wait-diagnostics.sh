#!/bin/sh
set -eu
cd "$(dirname "$0")"
[ "$#" -le 3 ] || { echo "usage: $0 [output-root] [workers:1..9] [dynamic]" >&2; exit 2; }
root=${1:-/sign-service/common-energy-v2-r6-wait-w9}
workers=${2:-9}
frequency=${3:-dynamic}
case "$root" in /*) ;; *) exit 2 ;; esac
case "$workers" in [1-9]) ;; *) echo 'workers must be 1..9' >&2; exit 2 ;; esac
[ "$frequency" = dynamic ] || { echo 'Use dynamic for the three common-scheduler diagnostics' >&2; exit 2; }
unset GROUP_PMP_SIGN_SLOT_TRACE GROUP_PMP_SIGN_SCHEDULE
check_cpus() {
  [ "${SIGN_SERVICE_DRY_RUN:-0}" != 1 ] || return 0
  online=$(cat /sys/devices/system/cpu/online)
  [ "$online" = 0-3 ] || { echo "Online CPUs: $online; expected 0-3; stop" >&2; exit 1; }
}
run_case() {
  mode=$1 reserves=$2 policy=$3 label=$4
  check_cpus
  sh ./run-sign-service.sh --mode "$mode" --workers "$workers" --reserve-slots "$reserves" \
    --requests 4000 --interval-us 10000 --burst 10 --input-bytes 256 --rounds 1 \
    --arrival-profile constant --wait-diagnostics 16 --cpu-sample-ms 200 \
    --gap-seconds 5 --sync-marker none --cpu-freq "$policy" --output "$root/$label"
  check_cpus
}
gap() { if [ "${SIGN_SERVICE_DRY_RUN:-0}" != 1 ]; then sleep 10; fi; }
run_case sync 0 ondemand sync-k0-ondemand
gap
run_case async auto ondemand async-kauto-ondemand
gap
run_case async auto ondemand-enclave-algo async-kauto-algo
echo "[sign] Common energy scheduler diagnostic traces complete: $root"
echo '[sign] Diagnostic-only: NOT formal energy comparison samples; retain all logs, metadata and CSVs'
