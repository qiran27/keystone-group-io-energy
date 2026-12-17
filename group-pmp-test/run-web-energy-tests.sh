#!/bin/sh
set -eu
cd "$(dirname "$0")"
root=${1:?ROOT workload stage TOKEN_FILE [ROUNDS=3] [RATES] [MODEL=placeholder]}
workload=${2:?hmac or json}
stage=${3:?smoke, interpolation, paired, compare}
token=${4:?absolute shared token file}
rounds=${5:-3}
rates=${6:-'100 600 1000'}
model=${7:-placeholder}
case "$workload" in hmac) bytes=256 ;; json) bytes=0 ;; *) exit 2 ;; esac
case "$stage" in smoke|interpolation|paired|compare) ;; *) exit 2 ;; esac
case "$rounds" in 1|2|3) ;; *) exit 2 ;; esac
case "$root/$token" in /*) ;; *) exit 2 ;; esac
case "$token" in /*) ;; *) exit 2 ;; esac
for rate in $rates; do
  case "$rate" in ''|*[!0-9]*) exit 2 ;; esac
  [ "$rate" -ge 1 ] && [ "$rate" -le 100000 ] || exit 2
done
if [ "$stage" = interpolation ]; then
  rates='100 200 300 400 500 600 700 800 900 1000 1100 1200 1300 1400 1500 1600 1700 1800 1900 2000'
fi
if [ "${WEB_TEST_DRY_RUN:-0}" != 1 ]; then
  [ ! -e "$root" ] || { echo 'Keep previous results; choose a new ROOT' >&2; exit 1; }
  mkdir -p "$root"
  printf 'case,workload,mode,policy,rate,repeat,status\n' > "$root/completion.csv"
  if [ "$stage/$model" = compare/placeholder ]; then
    python3 network/make-placeholder-models.py --output "$root/placeholder-models"
  fi
fi
count=0
run() {
  mode=$1 policy=$2 rate=$3 repeat=$4 kind=$5
  slots=0; [ "$mode" != async ] || slots=1
  requests=18000 probe=0 calibration=off
  if [ "$kind" = smoke ]; then requests=30; probe=1; fi
  if [ "$kind" = curve ] || [ "$kind" = capacity ]; then calibration=fixed; fi
  interval=$(((10000000+rate/2)/rate))
  out="$root/$kind/rate-$rate/repeat-$repeat/$mode-$policy"
  count=$((count+1))
  echo "[web] $count $workload $kind $mode $policy ${rate}rps repeat=$repeat"
  if [ "${WEB_TEST_DRY_RUN:-0}" = 1 ]; then return; fi
  [ "$(cat /sys/devices/system/cpu/online)" = 0-3 ] || { echo 'CPU online must be 0-3' >&2; exit 1; }
  set --
  if [ "$policy" = ondemand-enclave-algo ]; then
    if [ "$model" = placeholder ]; then
      set -- --network-model "$root/placeholder-models/$workload-placeholder.csv" --allow-placeholder-model 1
    else
      set -- --network-model "$model"
    fi
  fi
  if sh ./run-sign-service.sh --mode "$mode" --workers 3 --reserve-slots "$slots" \
    --workload "$workload" --web-check "$probe" --requests "$requests" --input-bytes "$bytes" \
    --interval-us "$interval" --burst 10 --rounds 1 --arrival-profile constant \
    --cpu-freq "$policy" --calibration "$calibration" --slo-deadline-ms 100 --slo-percentile 95 \
    --dvfs-window-ms 200 --cpu-sample-ms 1000 --gap-seconds 5 --sync-marker pulse --wait-diagnostics 0 \
    --http-bind "${WEB_BOARD_IP:-192.168.0.236}" --http-port 8080 --network-token-file "$token" \
    --output "$out" "$@"; then
    printf '%s,%s,%s,%s,%s,%s,COMPLETE\n' "$count" "$workload" "$mode" "$policy" "$rate" "$repeat" >> "$root/completion.csv"
  else
    printf '%s,%s,%s,%s,%s,%s,FAILED\n' "$count" "$workload" "$mode" "$policy" "$rate" "$repeat" >> "$root/completion.csv"
    exit 1
  fi
  [ "$(cat /sys/devices/system/cpu/online)" = 0-3 ] || exit 1
  sleep 5
}
if [ "$stage" = smoke ]; then
  run sync 750000 100 1 smoke; run async 750000 100 1 smoke
elif [ "$stage" = interpolation ]; then
  for freq in 375000 500000 750000 1500000; do
    for rate in $rates; do
      for repeat in $(seq 1 "$rounds"); do run async "$freq" "$rate" "$repeat" curve; done
    done
    for repeat in $(seq 1 "$rounds"); do run async "$freq" 4000 "$repeat" capacity; done
  done
  for repeat in $(seq 1 "$rounds"); do run sync 750000 4000 "$repeat" capacity; done
else
  for rate in $rates; do
    for repeat in $(seq 1 "$rounds"); do
      if [ "$stage" = paired ]; then
        order='sync async'; [ "$repeat" != 2 ] || order='async sync'
        for mode in $order; do run "$mode" 750000 "$rate" "$repeat" paired; done
      else
        case "$repeat" in 1) order='sync async algo' ;; 2) order='async algo sync' ;; *) order='algo sync async' ;; esac
        for item in $order; do
          case "$item" in algo) run async ondemand-enclave-algo "$rate" "$repeat" compare ;;
            *) run "$item" ondemand "$rate" "$repeat" compare ;; esac
        done
      fi
    done
  done
fi
echo "[web] COMPLETE cases=$count root=$root"
