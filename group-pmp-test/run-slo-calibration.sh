#!/bin/sh
set -eu
cd "$(dirname "$0")"
root=${1:-/energy-calibration/slo-three-lane-single-worker}
stage=${2:-all}
rounds=${3:-3}
[ "$#" -le 3 ] || exit 2
case "$root" in /*) ;; *) echo 'output must be absolute' >&2; exit 2 ;; esac
case "$stage" in all|capacity|sign-slo|sqlite-latency) ;; *) echo 'stage: all, capacity, sign-slo, sqlite-latency' >&2; exit 2 ;; esac
case "$rounds" in [1-9]|1[0-9]|20) ;; *) echo 'rounds must be 1..20' >&2; exit 2 ;; esac
dry=${CALIBRATION_DRY_RUN:-0}
case "$dry" in 0|1) ;; *) exit 2 ;; esac
unset SIGN_SERVICE_DRY_RUN CORE_ENERGY_DRY_RUN GROUP_PMP_SIGN_SLOT_TRACE \
  GROUP_PMP_SIGN_SCHEDULE GROUP_PMP_SIGN_WAIT_DIAGNOSTICS GROUP_PMP_LEASE_PATH_TRACE \
  GROUP_PMP_POWER_CALIBRATION GROUP_PMP_SQLITE_ENERGY_ALGO GROUP_PMP_SIGN_REQUEST_DVFS \
  GROUP_PMP_SQLITE_BLOCK_LATENCY GROUP_PMP_MOTIVATION_SYSTEM GROUP_PMP_MOTIVATION_CRYPTO_CSV
if [ "$dry" = 1 ]; then export SIGN_SERVICE_DRY_RUN=1 CORE_ENERGY_DRY_RUN=1; fi
check_cpus() {
  [ "$dry" = 0 ] || return 0
  online=$(cat /sys/devices/system/cpu/online)
  [ "$online" = 0-3 ] || { echo "CPU online=$online; expected 0-3; stop" >&2; exit 1; }
}
if [ "$dry" = 0 ]; then
  mkdir -p "$root"
  run=$(mktemp -d "$root/slo-calibration-$(date +%Y%m%d-%H%M%S).XXXXXXXX")
  printf 'case,status\n' > "$run/status.csv"
  printf '%s\n' 'schema=slo-calibration-v1' 'workers=3' 'lanes=3' \
    'workers_per_lane=1' 'sign_deadline_ms=100' 'sign_on_time_ratio=0.95' \
    'sign_scope=scheduled-arrival-to-host-receipt' 'sqlite_deadline=UNSET' \
    'sqlite_internal_unit=existing-buffer-batch-not-external-transaction' \
    'frequency_controller=off' 'driver_flags=N/Y/Y' 'power_source=external-meter-required' \
    'training=capacity-and-constant-sign-loads' 'holdout=phase-and-burst-sign-loads' \
    'sqlite_latency_runs=diagnostic-not-formal-energy' "rounds=$rounds" > "$run/slo-plan.txt"
else run=$root/DRY-RUN; fi
echo "[slo-calibration] Record external whole-board power BEFORE starting; keep peripherals unchanged. Results: $run"
execute() {
  label=$1; shift
  check_cpus
  echo "[slo-calibration] $label"
  if sh "$@"; then
    [ "$dry" = 1 ] || printf '%s,COMPLETE\n' "$label" >> "$run/status.csv"
  else
    [ "$dry" = 1 ] || printf '%s,FAILED\n' "$label" >> "$run/status.csv"
    echo "[slo-calibration] STOPPED: $label; preserve logs and meter recording" >&2
    exit 1
  fi
  check_cpus
  [ "$dry" = 1 ] || sleep 10
}
sign_case() {
  split=$1; name=$2; count=$3; interval=$4; burst=$5; profile=$6
  execute "$split/$name/freq-$khz" ./run-sign-service.sh \
    --calibration fixed --mode async --workers 3 --reserve-slots 1 \
    --arrival-profile "$profile" --requests "$count" --interval-us "$interval" \
    --burst "$burst" --input-bytes 256 --rounds "$rounds" --cpu-freq "$khz" \
    --cpu-sample-ms 1000 --gap-seconds 5 --sync-marker pulse \
    --output "$run/$split/$name/freq-$khz"
}
if [ "$stage" = all ] || [ "$stage" = capacity ]; then
  execute capacity ./run-energy-calibration.sh "$run/capacity" all "$rounds"
fi
if [ "$stage" = all ] || [ "$stage" = sign-slo ]; then
  for khz in 375000 500000 750000 1500000; do
    sign_case sign-training rate-100 6000 100000 10 constant
    sign_case sign-training rate-400 24000 25000 10 constant
    sign_case sign-training rate-750 45000 13333 10 constant
    sign_case sign-training rate-1000 60000 10000 10 constant
    sign_case sign-holdout phase-750-1000-750 50000 13333 10 phase-750-1000-750
    sign_case sign-holdout rate-1000-burst50 60000 50000 50 constant
  done
fi
if [ "$stage" = all ] || [ "$stage" = sqlite-latency ]; then
  for khz in 375000 500000 750000 1500000; do
    execute "sqlite-latency/freq-$khz" ./run-core-energy-scaling.sh \
      --calibration fixed --block-latency on --mode async --enclaves 3 \
      --cpu-freq "$khz" --cpu-sample-ms 1000 --gap-seconds 5 --boundary-gap-seconds 10 \
      --sync-marker pulse sqlite 3 3 "$rounds" 500MB cold aes-ecb-128 \
      "$run/sqlite-latency/freq-$khz"
  done
fi
echo "[slo-calibration] COMPLETE: $run. SLO ratios require request CSV analysis; power requires aligned meter data. No model coefficients were changed."
