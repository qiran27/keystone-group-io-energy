#!/bin/sh
set -eu
cd "$(dirname "$0")"
root=${1:-/energy-calibration/sign-paper-curves}
rounds=${2:-3}
rates=${3:-'200 300 600 1000'}
requests=${4:-18000}
[ "$#" -le 4 ] || exit 2
case "$root" in /*) ;; *) echo 'absolute output path required' >&2; exit 2 ;; esac
case "$rounds" in [3-9]|1[0-9]|20) ;; *) exit 2 ;; esac
case "$requests" in ''|*[!0-9]*) exit 2 ;; esac
[ "${#requests}" -le 6 ] && [ "$requests" -ge 1000 ] && [ "$requests" -le 100000 ] || exit 2
case "$rates" in ''|*[!0-9\ ]*) exit 2 ;; esac
for rate in $rates; do
  [ "${#rate}" -le 4 ] && [ "$rate" -ge 50 ] && [ "$rate" -le 2000 ] || exit 2
done
dry=${CALIBRATION_DRY_RUN:-0}
case "$dry" in 0|1) ;; *) exit 2 ;; esac
unset SIGN_SERVICE_DRY_RUN GROUP_PMP_SIGN_SLOT_TRACE GROUP_PMP_SIGN_SCHEDULE \
  GROUP_PMP_SIGN_WAIT_DIAGNOSTICS GROUP_PMP_SIGN_REQUEST_DVFS GROUP_PMP_POWER_CALIBRATION
[ "$dry" = 0 ] || export SIGN_SERVICE_DRY_RUN=1
check_cpus() {
  [ "$dry" = 1 ] || [ "$(cat /sys/devices/system/cpu/online)" = 0-3 ] || {
    echo 'CPU0-3 must be online; stop and recover' >&2; exit 1;
  }
}
echo "[sign-curves] TRAINING only: fixed reference requests=$requests; three lanes, one Worker/reserve per lane."
echo '[sign-curves] Burst=10, constant periodic arrivals. Record external board power including drain.'
for rate in $rates; do
  interval=$(( (10000000 + rate / 2) / rate ))
  for khz in 375000 500000 750000 1500000; do
    check_cpus
    sh ./run-sign-service.sh --calibration conditional --mode async \
      --workers 3 --reserve-slots 1 --arrival-profile constant \
      --requests "$requests" --interval-us "$interval" --burst 10 --input-bytes 256 \
      --rounds "$rounds" --cpu-freq "$khz" --cpu-sample-ms 1000 --gap-seconds 5 \
      --slo-deadline-ms 100 --slo-percentile 95 --dvfs-window-ms 200 --sync-marker pulse \
      --output "$root/rate-$rate/freq-$khz"
    check_cpus
    [ "$dry" = 1 ] || sleep 10
  done
done
echo '[sign-curves] Import aligned full-service energy and build frozen curves locally; validate on NEW rates/sequences.'
