#!/bin/sh
set -eu
cd "$(dirname "$0")"
root=${1:-/energy-calibration/sign-http-w3-n18000}
bind=${2:?usage: ROOT BOARD_LAN_IP TOKEN_FILE [REPEATS=3] [curve|capacity|all] [PREVIOUS_ROOT]}
token=${3:?provide the shared benchmark token file}
repeats=${4:-3}
stage=${5:-all}
previous=${6:-}
[ "$#" -le 6 ] || exit 2
case "$root" in /*) ;; *) echo 'Use an absolute output path' >&2; exit 2 ;; esac
case "$repeats" in 1|2|3|4|5) ;; *) echo 'repeats must be 1..5 (freeze requires >=3)' >&2; exit 2 ;; esac
case "$stage" in curve) points=80 ;; capacity) points=4 ;; all) points=84 ;; *) exit 2 ;; esac
total=$((points * repeats))
header=stage,rate_rps,frequency_khz,repeat,status
emit_point() {
  n=1
  while [ "$n" -le "$repeats" ]; do
    printf '%s,%s,%s,%s\n' "$1" "$2" "$3" "$n"
    n=$((n+1))
  done
}
plan=$(
  for freq in 375000 500000 750000 1500000; do
    if [ "$stage" != capacity ]; then
      r=100
      while [ "$r" -le 2000 ]; do emit_point curve "$r" "$freq"; r=$((r+100)); done
    fi
    if [ "$stage" != curve ]; then emit_point capacity 4000 "$freq"; fi
  done
)
completed=0
if [ -n "$previous" ]; then
  case "$previous" in /*) ;; *) echo 'Use an absolute previous root' >&2; exit 2 ;; esac
  index_file="$previous/completion.csv"
  [ -f "$index_file" ] || { echo "Missing $index_file" >&2; exit 1; }
  # Accept only a contiguous prefix of this exact plan, optionally followed
  # by one FAILED point. Never trust a row count alone or skip the failure.
  completed=$(printf '%s\n' "$plan" | awk -v header="$header" '
    NR == FNR { expected[++n]=$0; next }
    FNR == 1 { valid=($0==header); next }
    {
      if (failed || count>=n) valid=0
      else if ($0==expected[count+1] ",COMPLETE") count++
      else if ($0==expected[count+1] ",FAILED") failed=1
      else valid=0
    }
    END { if (!valid) exit 1; print count+0 }
  ' - "$index_file") || { echo "Invalid calibration prefix: $index_file" >&2; exit 1; }
  echo "[network-calibration] resume completed=$completed remaining=$((total-completed)) source=$previous"
  [ "$completed" -lt "$total" ] || { echo 'Plan already complete'; exit 0; }
fi
if [ "${NETWORK_CALIBRATION_DRY_RUN:-0}" != 1 ]; then
  [ ! -e "$root" ] || { echo 'Output exists; retain it and choose a new directory' >&2; exit 1; }
  mkdir -p "$(dirname "$root")"
  mkdir "$root"
  printf '%s\n' "$header" > "$root/completion.csv"
  if [ -n "$previous" ]; then
    printf 'previous_root=%s\ncarried_complete=%s\n' "$previous" "$completed" > "$root/resume-from.txt"
    printf '%s\n' "$plan" | awk -v carried="$completed" 'NR<=carried {print $0 ",COMPLETE"}' >> "$root/completion.csv"
  fi
fi
unset GROUP_PMP_SIGN_SLOT_TRACE GROUP_PMP_SIGN_SCHEDULE GROUP_PMP_SIGN_WAIT_DIAGNOSTICS \
  GROUP_PMP_SIGN_REQUEST_DVFS GROUP_PMP_POWER_CALIBRATION GROUP_PMP_SIGN_SYNC_MODEL
run_point() {
  kind=$1 rate=$2 khz=$3 repeat=$4
  interval=$(((10000000 + rate / 2) / rate))
  out="$root/$kind/rate-$rate/freq-$khz/repeat-$repeat"
  echo "[network-calibration] $((completed+1))/$total $kind ${rate}rps ${khz}kHz repeat=$repeat"
  if [ "${NETWORK_CALIBRATION_DRY_RUN:-0}" = 1 ]; then
    completed=$((completed+1)); return
  fi
  [ "$(cat /sys/devices/system/cpu/online)" = 0-3 ] || { echo 'CPU online must be 0-3' >&2; exit 1; }
  if sh ./run-sign-service.sh \
      --mode async --workers 3 --reserve-slots 1 \
      --requests 18000 --interval-us "$interval" --burst 10 --input-bytes 256 --rounds 1 \
      --arrival-profile constant --cpu-freq "$khz" --calibration fixed \
      --slo-deadline-ms 100 --slo-percentile 95 --dvfs-window-ms 200 \
      --cpu-sample-ms 1000 --gap-seconds 5 --sync-marker pulse --wait-diagnostics 0 \
      --http-bind "$bind" --http-port 8080 --network-token-file "$token" --output "$out"; then
    printf '%s,%s,%s,%s,COMPLETE\n' "$kind" "$rate" "$khz" "$repeat" >> "$root/completion.csv"
  else
    printf '%s,%s,%s,%s,FAILED\n' "$kind" "$rate" "$khz" "$repeat" >> "$root/completion.csv"
    exit 1
  fi
  [ "$(cat /sys/devices/system/cpu/online)" = 0-3 ] || exit 1
  completed=$((completed+1))
  sleep 5
}
ordinal=0
while IFS=, read -r kind rate khz repeat <&3; do
  ordinal=$((ordinal+1))
  [ "$ordinal" -gt "$completed" ] || continue
  run_point "$kind" "$rate" "$khz" "$repeat" 3<&-
done 3<<EOF
$plan
EOF
[ "$completed" -eq "$total" ] || exit 1
echo "[network-calibration] ALL COMPLETE $completed/$total: $root"
