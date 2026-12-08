#!/bin/sh
set -eu
cd "$(dirname "$0")"
root=${1:-/core-energy/sqlite-paper-energy-v1}
workers=${2:-3}
size=${3:-500MB}
rounds=${4:-3}
case "$root" in /*) ;; *) echo 'output root must be absolute' >&2; exit 2 ;; esac
case "$workers" in [1-9]|1[0-5]) ;; *) echo 'workers must be 1..15' >&2; exit 2 ;; esac
case "$size" in sweep|60MB|100MB|200MB|300MB|400MB|500MB) ;; *) exit 2 ;; esac
case "$rounds" in [1-9]|1[0-9]|20) ;; *) exit 2 ;; esac
[ "$#" -le 4 ] || exit 2
unset GROUP_PMP_SIGN_SLOT_TRACE SIGN_SERVICE_DRY_RUN GROUP_PMP_SIGN_SCHEDULE GROUP_PMP_SIGN_WAIT_DIAGNOSTICS
run_case() {
  mode=$1; policy=$2
  if [ "${CORE_ENERGY_DRY_RUN:-0}" != 1 ]; then
    online=$(cat /sys/devices/system/cpu/online)
    [ "$online" = 0-3 ] || { echo "CPU online=$online; expected 0-3" >&2; exit 1; }
  fi
  sh ./run-core-energy-scaling.sh --mode "$mode" --enclaves "$workers" \
    --cpu-freq "$policy" --cpu-sample-ms 1000 --gap-seconds 5 \
    --boundary-gap-seconds 10 --sync-marker pulse \
    sqlite 3 "$workers" "$rounds" "$size" cold aes-ecb-128 "$root/$mode-$policy"
  if [ "${CORE_ENERGY_DRY_RUN:-0}" != 1 ]; then
    online=$(cat /sys/devices/system/cpu/online)
    [ "$online" = 0-3 ] || { echo "CPU restore failed: online=$online" >&2; exit 1; }
  fi
}
run_case sync ondemand
[ "${CORE_ENERGY_DRY_RUN:-0}" = 1 ] || sleep 10
run_case async ondemand
[ "${CORE_ENERGY_DRY_RUN:-0}" = 1 ] || sleep 10
run_case async ondemand-enclave-algo
