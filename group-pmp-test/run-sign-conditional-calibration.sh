#!/bin/sh
set -eu
cd "$(dirname "$0")"
root=${1:-/energy-calibration/sign-unified-three-worker}
workers=${2:-3}
rounds=${3:-3}
rates=${4:-'1000'}
[ "$#" -le 4 ] || exit 2
case "$root" in /*) ;; *) echo 'output must be absolute' >&2; exit 2 ;; esac
[ "$workers" = 3 ] || { echo 'Unified calibration uses exactly three lanes, one Worker/lane (workers=3)' >&2; exit 2; }
case "$rounds" in [2-9]|1[0-9]|20) ;; *) echo 'at least two calibration rounds are required' >&2; exit 2 ;; esac
case "$rates" in ''|*[!0-9\ ]*) echo 'rates must be a quoted space-separated integer list' >&2; exit 2 ;; esac
for rate in $rates; do
  [ "${#rate}" -le 4 ] && [ "$rate" -ge 1 ] && [ "$rate" -le 1600 ] || exit 2
done
dry=${CALIBRATION_DRY_RUN:-0}
case "$dry" in 0|1) ;; *) exit 2 ;; esac
unset SIGN_SERVICE_DRY_RUN GROUP_PMP_SIGN_SLOT_TRACE GROUP_PMP_SIGN_SCHEDULE \
  GROUP_PMP_SIGN_WAIT_DIAGNOSTICS GROUP_PMP_LEASE_PATH_TRACE \
  GROUP_PMP_SIGN_REQUEST_DVFS GROUP_PMP_POWER_CALIBRATION
if [ "$dry" = 1 ]; then export SIGN_SERVICE_DRY_RUN=1; fi
check_cpus() {
  [ "$dry" = 1 ] || [ "$(cat /sys/devices/system/cpu/online)" = 0-3 ] || {
    echo 'Expected CPU0-3 online; stop and recover first' >&2; exit 1;
  }
}
echo '[sign-risk] Fixed-frequency TRAINING, not an energy comparison or SLO validation.'
echo '[sign-risk] Unified reference: three lanes, one Worker and one reserve/lane; not target-topology certification.'
echo '[sign-risk] Record external board power; preserve per-request CSVs for deadline risk fitting.'
for khz in 375000 500000 750000 1500000; do
  for rate in $rates; do
    check_cpus
    interval=$(( (10000000 + rate / 2) / rate ))
    sh ./run-sign-service.sh \
      --calibration conditional --mode async --workers "$workers" --reserve-slots 1 \
      --requests "$((rate * 60))" --interval-us "$interval" --burst 10 \
      --input-bytes 256 --rounds "$rounds" --cpu-freq "$khz" \
      --cpu-sample-ms 1000 --gap-seconds 5 --sync-marker pulse \
      --output "$root/sign-training/w${workers}-rate${rate}/freq-$khz"
    check_cpus
    [ "$dry" = 1 ] || sleep 10
  done
done
echo "[sign-risk] COMPLETE: $root. Build the empirical table locally from these records, then rebuild; validation uses NEW arrivals/runs."
