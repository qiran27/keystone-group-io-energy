#!/bin/sh
set -eu
cd "$(dirname "$0")"
[ "$#" -le 3 ] || { echo "usage: $0 [output-root] [workers:1..9] [dynamic]" >&2; exit 2; }
root=${1:-/sign-service/common-energy-w9-rate1000}
workers=${2:-9}
kind=${3:-dynamic}
case "$root" in /*) ;; *) exit 2 ;; esac
case "$workers" in [1-9]) ;; *) exit 2 ;; esac
case "$kind" in dynamic) ;; *) echo 'Use dynamic for the three common energy scheduler comparisons.' >&2; exit 2 ;; esac
unset GROUP_PMP_SIGN_SLOT_TRACE GROUP_PMP_SIGN_SCHEDULE
check_cpus() {
  [ "${SIGN_SERVICE_DRY_RUN:-0}" != 1 ] || return 0
  online=$(cat /sys/devices/system/cpu/online)
  [ "$online" = 0-3 ] || { echo "Online CPUs: $online; expected 0-3" >&2; exit 1; }
}
run_case() {
  mode=$1 slots=$2 freq=$3 label=$4
  shift 4
  check_cpus
  sh ./run-sign-service.sh --mode "$mode" --reserve-slots "$slots" --workers "$workers" \
    --arrival-profile constant --requests 60000 --interval-us 10000 --burst 10 \
    --input-bytes 256 --rounds 3 --cpu-freq "$freq" \
    --cpu-sample-ms 1000 --gap-seconds 5 --sync-marker pulse \
    --output "$root/$label" "$@"
  check_cpus
}
gap() { if [ "${SIGN_SERVICE_DRY_RUN:-0}" != 1 ]; then sleep 10; fi; }
  run_case sync 0 ondemand sync-k0-ondemand
  gap
  run_case async auto ondemand async-kauto-ondemand
  gap
  run_case async auto ondemand-enclave-algo async-kauto-algo
echo "[sign-common-energy] COMPLETE results=$root"
