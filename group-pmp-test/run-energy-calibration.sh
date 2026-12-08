#!/bin/sh
set -eu
cd "$(dirname "$0")"
root=${1:-/energy-calibration/three-lane-single-worker}
suite=${2:-all}
rounds=${3:-3}
[ "$#" -le 3 ] || exit 2
case "$root" in /*) ;; *) echo 'output must be absolute' >&2; exit 2 ;; esac
case "$suite" in all|sign|sqlite) ;; *) echo 'suite must be all, sign or sqlite' >&2; exit 2 ;; esac
case "$rounds" in [1-9]|1[0-9]|20) ;; *) echo 'rounds must be 1..20' >&2; exit 2 ;; esac
dry=${CALIBRATION_DRY_RUN:-0}
case "$dry" in 0|1) ;; *) exit 2 ;; esac
unset GROUP_PMP_SIGN_SLOT_TRACE SIGN_SERVICE_DRY_RUN CORE_ENERGY_DRY_RUN \
  GROUP_PMP_SIGN_SCHEDULE GROUP_PMP_SIGN_WAIT_DIAGNOSTICS GROUP_PMP_LEASE_PATH_TRACE \
  GROUP_PMP_POWER_CALIBRATION GROUP_PMP_SQLITE_ENERGY_ALGO GROUP_PMP_SIGN_REQUEST_DVFS
if [ "$dry" = 1 ]; then export SIGN_SERVICE_DRY_RUN=1 CORE_ENERGY_DRY_RUN=1; fi
check_cpus() {
  [ "$dry" = 0 ] || return 0
  online=$(cat /sys/devices/system/cpu/online)
  [ "$online" = 0-3 ] || { echo "CPU online=$online; expected 0-3; stop" >&2; exit 1; }
}
if [ "$dry" = 0 ]; then
  mkdir -p "$root"
  run=$(mktemp -d "$root/calibration-$(date +%Y%m%d-%H%M%S).XXXXXXXX")
  printf 'suite,frequency_khz,status\n' > "$run/status.csv"
  printf 'schema=fixed-calibration-v1\nworkers=3\nlanes=3\nworkers_per_lane=1\ndriver_flags=N/Y/Y\nfrequency_controller=off\nsign_rate_rps=2000\nsign_requests=100000\nsign_arrival_seconds=50\nsqlite_size=500MB\nrounds=%s\npower_source=external-meter-required\n' "$rounds" > "$run/calibration-plan.txt"
else run=$root/DRY-RUN; fi
echo "[calibration] Start external meter BEFORE this command; keep the board/peripherals unchanged. Results: $run"
for workload in sign sqlite; do
  [ "$suite" = all ] || [ "$suite" = "$workload" ] || continue
  for khz in 375000 500000 750000 1500000; do
    check_cpus
    echo "[calibration] suite=$workload fixed_khz=$khz rounds=$rounds driver=N/Y/Y controller=off"
    if [ "$workload" = sign ]; then
      set -- ./run-sign-service.sh --calibration fixed --mode async --workers 3 --reserve-slots 1 \
        --arrival-profile constant --requests 100000 --interval-us 5000 --burst 10 \
        --input-bytes 256 --rounds "$rounds" --cpu-freq "$khz" \
        --cpu-sample-ms 1000 --gap-seconds 5 --sync-marker pulse --output "$run/sign/freq-$khz"
    else
      set -- ./run-core-energy-scaling.sh --calibration fixed --mode async --enclaves 3 \
        --cpu-freq "$khz" --cpu-sample-ms 1000 --gap-seconds 5 --boundary-gap-seconds 10 \
        --sync-marker pulse sqlite 3 3 "$rounds" 500MB cold aes-ecb-128 "$run/sqlite/freq-$khz"
    fi
    if sh "$@"; then
      [ "$dry" = 1 ] || printf '%s,%s,COMPLETE\n' "$workload" "$khz" >> "$run/status.csv"
    else
      [ "$dry" = 1 ] || printf '%s,%s,FAILED\n' "$workload" "$khz" >> "$run/status.csv"
      echo "[calibration] stopped: $workload/$khz; preserve meter recording and logs" >&2
      exit 1
    fi
    check_cpus
    [ "$dry" = 1 ] || sleep 10
  done
done
echo "[calibration] COMPLETE: $run; power awaits meter import; capacity requires backlog evidence, not the nominal arrival rate"
