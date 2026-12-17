#!/bin/sh
set -eu
cd "$(dirname "$0")"
usage() {
  echo "usage: $0 [--mode async|sync|sync-wave] [--workers 1..9] [--requests 1..100000] [--interval-us 0..60000000] [--burst 1..100000] [--input-bytes 0..1024] [--rounds 1..20] [--gap-seconds 0..600] [--cpu-freq sweep|max|ondemand|ondemand-enclave|KHZ] [--cpu-sample-ms 100..60000] [--sync-marker pulse|none] [--output /absolute/path]"
  echo '--arrival-profile constant|low-high-low|phase-750-1000-750; phased runs use 20s per stage and burst 10'
  echo 'low-high-low: 16000 requests, interval-us 50000; phase-750-1000-750: 50000 requests, interval-us 13333'
  echo '--cpu-freq ondemand-enclave-algo: Async 1..9 workers, or Sync 3 workers with its own --sync-model; shared policy0 controller'
  echo 'All modes retain common-energy-sched-v2; Sync algorithm reuses selection rules, not Async calibration'
  echo '--request-scheduler common-energy: the only scheduler; legacy baseline/continuation and algo-schedule selectors are retired'
  echo '--cpu-freq ondemand-enclave-idle: matched driver wait/idle settings, native ondemand selects frequencies'
  echo '--cpu-freq sweep: sequential fixed 375000, 500000, 750000, 1500000 kHz; rounds apply to EACH frequency.'
  echo '--reserve-slots auto|0..3: default auto, one shared reserve per Worker on each lane; Sync defaults to 0'
  echo '--wait-diagnostics N: 0 disables (default); N>0 samples every Nth request and traces all READY/ACK edges; diagnostic runs are NOT energy results'
  echo '--calibration fixed: three Workers, Async K1 or per-worker Sync K0, explicit fixed kHz; matched N/Y/Y driver, progress capture and 15s resident idle; no DVFS controller'
  echo '--calibration conditional: fixed-OPP request-risk training for 1..9 Workers; matched N/Y/Y, no controller; never mix with held-out validation'
  echo '--slo-deadline-ms 1..60000 --slo-percentile 1..100 --dvfs-window-ms 20..5000: defaults 100 / 95 / 200; curves must match percentile and window'
  echo '--backlog-beta off|0.10|0.20|0.25|0.30|0.40|0.50 --backlog-start natural|750000: local W3 Async P95 W200; sweep 800/1000rps D400'
  echo 'Paired validation requires off or 0.50 and start 750000: 800/1000rps D800/1000; short probes 600rps D50, 800rps D200'
  echo 'Frozen grid: --backlog-beta 0.50 --backlog-start 750000 only where the model admits 1500 MHz alone'
  echo '--predict-deadlines-ms "50 100 ...": immutable four-OPP initial-rate forecasts before each round; no control of native/fixed policies'
  echo '--sync-model /absolute/model.csv: frozen Sync K0 N/Y/Y measurements; required for Sync+algorithm and Sync predictions'
  echo '--http-bind BOARD_LAN_IP --http-port 8080 --network-token-file /absolute/token: HTTP benchmark, Ubuntu client generates input and verifies results'
  echo '--network-model /absolute/model.csv: independent HTTP measurements; mandatory for network+algorithm, never reuse local replay curves'
  echo '--workload sign|hmac|json: hmac uses 256 bytes, json uses 0 bytes; Web-only extension'
  echo '--allow-placeholder-model 0|1: explicit wiring-only models, excluded from formal evidence; --web-check 1 tests tampered HMAC input'
  echo 'Sync+ondemand-enclave-idle uses native ondemand with matched N/Y/Y driver flags, without algorithm control'
  echo 'phase-200-1200-200: 18000 requests, interval-us 50000, burst10; continuous 15s/10s/15s'
  echo 'Defaults: async, 3 Workers, 300 requests, 100000 us between bursts, 1 request/burst, 256 bytes, 3 rounds, 5s gap, max frequency, pulse markers.'
  echo 'Sync: independent blocking Workers, one request per Worker, at most workers outstanding; sync-wave: legacy whole-wave barrier. Async: original credit pipeline.'
  echo 'Start meter recording before this command; stop after COMPLETE. Markers are outside service windows.'
  echo 'Host+Master CPU0; persistent Workers across CPU1-3. Local replay unless --http-bind is specified. Benchmark key only.'
}
workers=3 requests=300 interval=100000 burst=1 bytes=256 rounds=3 gap=5 freq=max sample_ms=1000 root=/sign-service
mode=async sync_marker=pulse profile=constant
scheduler=common-energy
reserves=auto
wait_diagnostics=0
calibration=off
deadline_ms=100 percentile=95 window_ms=200
backlog_beta=off backlog_start=natural
unset GROUP_PMP_SIGN_BACKLOG_STAGE GROUP_PMP_SIGN_BACKLOG_BETA_PCT GROUP_PMP_SIGN_BACKLOG_PRESET
predict_limits=
sync_model=
http_bind= http_port=8080 network_token= network_model=
workload=sign placeholder=0 web_check=0
unset GROUP_PMP_WEB_WORKLOAD GROUP_PMP_WEB_PLACEHOLDER GROUP_PMP_WEB_CHECK
unset GROUP_PMP_SIGN_NETWORK_SOCKET GROUP_PMP_SIGN_NETWORK_MODEL
unset GROUP_PMP_SIGN_SYNC_MODEL GROUP_PMP_SIGN_PREDICTION_MODE GROUP_PMP_SIGN_PREDICTION_PROFILE
while [ "$#" -gt 0 ]; do
  case "$1" in -h|--help) usage; exit 0 ;; esac
  [ "$#" -ge 2 ] || { usage; exit 2; }
  case "$1" in
    --workers) workers=$2 ;; --requests) requests=$2 ;; --interval-us) interval=$2 ;;
    --burst) burst=$2 ;; --input-bytes) bytes=$2 ;; --rounds) rounds=$2 ;;
    --gap-seconds) gap=$2 ;; --cpu-freq) freq=$2 ;; --cpu-sample-ms) sample_ms=$2 ;;
    --mode) mode=$2 ;; --sync-marker) sync_marker=$2 ;;
    --reserve-slots) reserves=$2 ;;
    --wait-diagnostics) wait_diagnostics=$2 ;;
    --calibration) calibration=$2 ;;
    --slo-deadline-ms) deadline_ms=$2 ;;
    --slo-percentile) percentile=$2 ;;
    --dvfs-window-ms) window_ms=$2 ;;
    --backlog-beta) backlog_beta=$2 ;; --backlog-start) backlog_start=$2 ;;
    --predict-deadlines-ms) predict_limits=$2 ;;
    --sync-model) sync_model=$2 ;;
    --http-bind) http_bind=$2 ;; --http-port) http_port=$2 ;;
    --network-token-file) network_token=$2 ;; --network-model) network_model=$2 ;;
    --workload) workload=$2 ;; --allow-placeholder-model) placeholder=$2 ;; --web-check) web_check=$2 ;;
    --request-scheduler) scheduler=$2 ;;
    --arrival-profile) profile=$2 ;; --output) root=$2 ;; *) usage; exit 2 ;;
  esac
  shift 2
done
case "$workload" in sign|hmac|json) ;; *) echo 'workload must be sign, hmac or json' >&2; exit 2 ;; esac
case "$placeholder/$web_check" in 0/0|0/1|1/0|1/1) ;; *) exit 2 ;; esac
if [ "$workload" != sign ]; then
  [ -n "$http_bind" ] || { echo 'Web workloads require --http-bind' >&2; exit 2; }
  case "$workload/$bytes" in hmac/256|json/0) ;; *) echo 'HMAC: --input-bytes 256; JSON: --input-bytes 0' >&2; exit 2 ;; esac
elif [ "$placeholder/$web_check" != 0/0 ]; then
  echo 'Placeholder/probe switches are only for new Web workloads' >&2; exit 2
fi
export GROUP_PMP_WEB_WORKLOAD=$workload GROUP_PMP_WEB_PLACEHOLDER=$placeholder GROUP_PMP_WEB_CHECK=$web_check
if [ -n "$http_bind" ]; then
  case "$http_bind" in *[!0-9.]*|'') echo 'Use a numeric LAN IPv4 bind address' >&2; exit 2 ;; esac
  case "$network_token" in /*) ;; *) echo 'HTTP needs an absolute token-file path' >&2; exit 2 ;; esac
  [ "$profile/$wait_diagnostics" = constant/0 ] && [ "$interval" -gt 0 ] || { echo 'HTTP v1 requires constant positive cadence and no diagnostics' >&2; exit 2; }
  [ -z "$sync_model$predict_limits" ] || { echo 'Local models/prediction snapshots cannot be used for HTTP' >&2; exit 2; }
  if [ "$freq" = ondemand-enclave-algo ]; then
    case "$network_model" in /*) ;; *) echo 'Calibrate HTTP before algorithm evaluation: --network-model is required' >&2; exit 2 ;; esac
  fi
elif [ -n "$network_token$network_model" ]; then
  echo '--http-bind is required for network options' >&2; exit 2
fi
bounded() {
  case "$1" in ''|*[!0-9]*) return 1 ;; esac
  [ "${#1}" -le 9 ] && [ "$1" -ge "$2" ] && [ "$1" -le "$3" ]
}
bounded "$workers" 1 9 && bounded "$requests" 1 100000 && bounded "$interval" 0 60000000 &&
  bounded "$burst" 1 100000 && bounded "$bytes" 0 1024 && bounded "$rounds" 1 20 &&
  bounded "$gap" 0 600 && bounded "$sample_ms" 100 60000 || { usage; exit 2; }
bounded "$wait_diagnostics" 0 100000 || { usage; exit 2; }
bounded "$http_port" 1 65535 || { usage; exit 2; }
bounded "$deadline_ms" 1 60000 && bounded "$percentile" 1 100 && bounded "$window_ms" 20 5000 || { usage; exit 2; }
seen_limits=' '
for limit in $predict_limits; do
  bounded "$limit" 1 60000 || { usage; exit 2; }
  case "$limit" in 0*) usage; exit 2 ;; esac
  case "$seen_limits" in *" $limit "*) echo 'Duplicate prediction deadline' >&2; exit 2 ;; esac
  seen_limits="$seen_limits$limit "
done
if [ -n "$predict_limits" ]; then
  case "$profile" in constant|phase-200-1200-200) ;; *) echo 'Unsupported prediction profile' >&2; exit 2 ;; esac
  [ "$interval" -gt 0 ] || { echo 'Preplay prediction requires a positive initial interval' >&2; exit 2; }
fi
if [ -n "$sync_model" ]; then
  [ "$mode" = sync ] || { echo 'Sync models cannot be applied to Async or sync-wave' >&2; exit 2; }
  case "$sync_model" in /*) ;; *) echo 'Use an absolute Sync model path' >&2; exit 2 ;; esac
  export GROUP_PMP_SIGN_SYNC_MODEL=$sync_model
fi
if [ -z "$http_bind" ] && [ "$mode" = sync ] && { [ "$freq" = ondemand-enclave-algo ] || [ -n "$predict_limits" ]; }; then
  [ -n "$sync_model" ] || { echo 'Sync requires its own frozen --sync-model; Async coefficients are not allowed' >&2; exit 2; }
  [ "$workers/$requests/$bytes/$burst/$percentile/$window_ms" = 3/18000/256/10/95/200 ] || { echo 'Sync model study requires W3/N18000/bytes256/burst10/P95/W200ms' >&2; exit 2; }
fi
if [ -n "$predict_limits" ]; then
  [ "$mode" != sync-wave ] || { echo 'No sync-wave model exists' >&2; exit 2; }
  export GROUP_PMP_SIGN_PREDICTION_MODE=$mode GROUP_PMP_SIGN_PREDICTION_PROFILE=$profile
fi
export GROUP_PMP_SIGN_DEADLINE_MS=$deadline_ms GROUP_PMP_SIGN_PERCENTILE=$percentile GROUP_PMP_SIGN_DVFS_WINDOW_MS=$window_ms
unset GROUP_PMP_POWER_CALIBRATION
case "$calibration" in
  off) ;;
  fixed)
    [ "$workers/$wait_diagnostics" = 3/0 ] || { usage; exit 2; }
    case "$mode/$reserves" in async/1|async/auto|sync/0|sync/auto) ;; *) usage; exit 2 ;; esac
    case "$freq" in 375000|500000|750000|1500000) ;; *) usage; exit 2 ;; esac
    export GROUP_PMP_POWER_CALIBRATION=fixed-v1 ;;
  conditional)
    [ "$mode/$wait_diagnostics" = async/0 ] || { usage; exit 2; }
    case "$freq" in 375000|500000|750000|1500000) ;; *) usage; exit 2 ;; esac
    export GROUP_PMP_POWER_CALIBRATION=conditional-v1 ;;
  *) usage; exit 2 ;;
esac
if [ "$wait_diagnostics" != 0 ]; then
  [ "$rounds" = 1 ] && [ "$freq" != sweep ] || { echo 'Diagnostics require one round and no frequency sweep' >&2; exit 2; }
fi
export GROUP_PMP_SIGN_WAIT_DIAGNOSTICS=$wait_diagnostics
export GROUP_PMP_LEASE_PATH_TRACE=0
[ "$wait_diagnostics" = 0 ] || export GROUP_PMP_LEASE_PATH_TRACE=1
[ "$(( (requests - 1) / burst * interval ))" -le 3000000000 ] || { echo 'Schedule exceeds 3000 seconds' >&2; exit 2; }
case "$root" in /*) ;; *) usage; exit 2 ;; esac
case "$mode" in sync|sync-wave|async) ;; *) usage; exit 2 ;; esac
if [ "$reserves" = auto ] && [ "$mode" != async ]; then reserves=0; fi
case "$reserves:$mode" in auto:async|0:*|[123]:async) ;; *) usage; exit 2 ;; esac
case "$backlog_start" in natural) preset=0 ;; 750000) preset=1 ;; *) usage; exit 2 ;; esac
case "$backlog_beta" in
  off) beta_pct=0 ;;
  0.10|0.20|0.25|0.30|0.40|0.50) beta_pct=${backlog_beta#0.} ;;
  *) echo 'Unsupported --backlog-beta; use off, 0.10, 0.20, 0.25, 0.30, 0.40 or 0.50' >&2; exit 2 ;;
esac
if [ "$beta_pct" != 0 ] || [ "$preset" = 1 ]; then
  [ "$mode/$workers/$requests/$burst/$bytes/$profile/$workload" = async/3/18000/10/256/constant/sign ] &&
    [ "$freq/$percentile/$window_ms/$calibration/$wait_diagnostics" = ondemand-enclave-algo/95/200/off/0 ] &&
    [ -z "$http_bind" ] && { [ "$reserves" = 1 ] || [ "$reserves" = auto ]; } || {
      echo 'Backlog experiment requires local Async W3/K1 N18000 burst10 256B P95 W200 algorithm' >&2
      exit 2
    }
  case "$interval:$deadline_ms" in
    12500:400|10000:400) ;;
    12500:800|12500:1000|10000:800|10000:1000|16667:50|12500:200)
      case "$preset:$beta_pct" in
        1:0|1:50) ;;
        *) echo 'Validation requires --backlog-start 750000 and --backlog-beta off or 0.50' >&2; exit 2 ;;
      esac ;;
    *)
      case "$preset:$beta_pct:$deadline_ms" in
        1:50:50|1:50:100|1:50:200|1:50:400|1:50:800|1:50:1000) ;;
        *) echo 'Unsupported backlog experiment beta, start or deadline' >&2; exit 2 ;;
      esac
      [ "$interval" -ge 5000 ] && [ "$interval" -le 100000 ] || exit 2
      rate=$(((10000000+interval/2)/interval))
      { [ "$rate" = 250 ] || [ $((rate%100)) = 0 ]; } &&
        [ "$interval" = "$(((10000000+rate/2)/rate))" ] || exit 2 ;;
  esac
  export GROUP_PMP_SIGN_BACKLOG_BETA_PCT=$beta_pct GROUP_PMP_SIGN_BACKLOG_PRESET=$preset
fi
case "$scheduler" in common-energy) ;; *) echo 'Use the common energy scheduler; old scheduler selectors are retired' >&2; exit 2 ;; esac
if [ "$reserves" = auto ]; then
  export GROUP_PMP_SIGN_RESERVES=4
else
  export GROUP_PMP_SIGN_RESERVES=$reserves
fi
case "$sync_marker" in pulse|none) ;; *) usage; exit 2 ;; esac
case "$profile" in
  constant) set -- ;;
  low-high-low) [ "$requests/$interval/$burst" = 16000/50000/10 ] || { usage; exit 2; }; set -- "$profile" ;;
  phase-750-1000-750) [ "$requests/$interval/$burst" = 50000/13333/10 ] || { usage; exit 2; }; set -- "$profile" ;;
  phase-200-1200-200) [ "$requests/$interval/$burst" = 18000/50000/10 ] || { usage; exit 2; }; set -- "$profile" ;;
  *) usage; exit 2 ;;
esac
if [ "$freq" = sweep ]; then
  [ -z "$http_bind" ] || { echo 'Use run-sign-network-calibration.sh for the HTTP sweep' >&2; exit 2; }
  sweep=$root/sweep-dry-run
  if [ "${SIGN_SERVICE_DRY_RUN:-0}" != 1 ]; then
    mkdir -p "$root"
    sweep=$(mktemp -d "$root/sweep-$(date +%Y%m%d-%H%M%S).XXXXXXXX")
    printf 'frequency_khz,status\n' > "$sweep/sweep-status.csv"
  fi
  for khz in 375000 500000 750000 1500000; do
    echo "[sign-sweep] frequency_khz=$khz rounds=$rounds results=$sweep"
    if sh ./run-sign-service.sh --mode "$mode" --workers "$workers" --requests "$requests" \
        --interval-us "$interval" --burst "$burst" --input-bytes "$bytes" --rounds "$rounds" \
        --gap-seconds "$gap" --cpu-freq "$khz" --cpu-sample-ms "$sample_ms" \
        --slo-deadline-ms "$deadline_ms" --slo-percentile "$percentile" --dvfs-window-ms "$window_ms" \
        --predict-deadlines-ms "$predict_limits" \
        --sync-model "$sync_model" \
        --sync-marker "$sync_marker" --reserve-slots "$reserves" --arrival-profile "$profile" --output "$sweep/freq-$khz"; then
      if [ "${SIGN_SERVICE_DRY_RUN:-0}" != 1 ]; then printf '%s,COMPLETE\n' "$khz" >> "$sweep/sweep-status.csv"; fi
    else
      if [ "${SIGN_SERVICE_DRY_RUN:-0}" != 1 ]; then printf '%s,FAILED\n' "$khz" >> "$sweep/sweep-status.csv"; fi
      echo "[sign-sweep][ERROR] stopped at frequency_khz=$khz results=$sweep" >&2
      exit 1
    fi
  done
  echo "[sign-sweep] COMPLETE results=$sweep"
  exit 0
fi
unset GROUP_PMP_CPU_FREQ_KHZ GROUP_PMP_ENCLAVE_POWER_SESSION GROUP_PMP_CPU_FREQ_STATE GROUP_PMP_SIGN_REQUEST_DVFS
export GROUP_PMP_SIGN_SCHEDULE=common-energy
enclave_scheduler=common-energy-sched-v2
fixed_slice_us=0
unset GROUP_PMP_LEASE_TEST_FALLBACK GROUP_PMP_TEST_MODE
unset GROUP_PMP_ENERGY_IDLE_STATS GROUP_PMP_ENERGY_IDLE_EVENTS GROUP_PMP_ENERGY_DVFS_STATS GROUP_PMP_ENERGY_LEASE_STATS
export GROUP_PMP_AES_ALLOW_UNFIXED_FREQUENCY=0
case "$freq" in
  max) export GROUP_PMP_CPU_FREQ_MODE=fixed ;;
  ondemand|ondemand-enclave) export GROUP_PMP_CPU_FREQ_MODE=ondemand ;;
  ondemand-enclave-algo|ondemand-enclave-idle)
    [ "$mode" != sync-wave ] || { usage; exit 2; }
    [ "$freq" != ondemand-enclave-idle ] || [ "$workers" = 3 ] || { usage; exit 2; }
    export GROUP_PMP_CPU_FREQ_MODE=ondemand
    if [ "$freq" != ondemand-enclave-idle ]; then export GROUP_PMP_SIGN_REQUEST_DVFS=direct-energy; fi ;;
  *) bounded "$freq" 1 999999999 || { usage; exit 2; }
     export GROUP_PMP_CPU_FREQ_MODE=fixed GROUP_PMP_CPU_FREQ_KHZ=$freq ;;
esac
if [ "${SIGN_SERVICE_DRY_RUN:-0}" = 1 ]; then
  echo "reserve_slots_per_lane=$reserves"
  echo "request_scheduler=$scheduler"
  echo "enclave_scheduler=$enclave_scheduler scheduler_fixed_slice_us=$fixed_slice_us"
  echo "wait_diagnostics=$wait_diagnostics"
  echo "slo_deadline_ms=$deadline_ms slo_target_percentile=$percentile dvfs_window_ms=$window_ms slo_percentile=nearest-rank"
  echo "calibration=$calibration frequency_controller=${GROUP_PMP_SIGN_REQUEST_DVFS:-off}"
  echo "preplay_prediction_deadlines_ms=$predict_limits"
  echo "backlog_beta=$backlog_beta backlog_start=$backlog_start"
  echo "sync_model=$sync_model"
  echo "http_bind=$http_bind http_port=$http_port network_model=$network_model"
  echo "workload=$workload allow_placeholder=$placeholder correctness_probe=$web_check"
  [ "$calibration" = off ] || echo 'calibration_driver_flags=N/Y/Y'
  for lane in 0 1 2; do
    count=$reserves
    [ "$reserves" != auto ] || count=$(( (workers + 2 - lane) / 3 ))
    echo "lane${lane}_reserve_slots=$count"
  done
  echo "sign-service-v2 mode=$mode workers=$workers requests=$requests interval_us=$interval burst=$burst input_bytes=$bytes rounds=$rounds gap=$gap cpu_freq=$freq sync_marker=$sync_marker root=$root arrival_profile=$profile"
  exit 0
fi
grep -aq 'common-energy-sched-v2' ./group-pmp-test-runner || { echo 'Deploy rebuilt common energy v2 scheduler runner and SM boot firmware' >&2; exit 1; }
if [ "$beta_pct" != 0 ] || [ "$preset" = 1 ]; then
  grep -aq 'sign-backlog-grid-w200-c1-b50-20261216' ./group-pmp-test-runner || {
    echo 'Deploy rebuilt fixed-beta grid Host runner' >&2; exit 1;
  }
fi
grep -aq 'sign-response-slo-v2' ./group-pmp-test-runner || { echo 'Deploy rebuilt configurable-response-SLO signing runner for all comparison groups' >&2; exit 1; }
grep -aq 'sign-sync-per-worker-v1-20261208' ./group-pmp-test-runner || {
  echo 'Deploy rebuilt per-worker Sync runner, Master and Worker together (protocol v2)' >&2; exit 1;
}
if [ -n "$sync_model" ] || [ "$profile" = phase-200-1200-200 ]; then
  grep -aq 'sign-sync-dvfs-model-v1-20261209' ./group-pmp-test-runner || {
    echo 'Deploy the 20261209 Sync model/continuous-phase Host runner' >&2; exit 1;
  }
fi
if [ "$calibration" != off ]; then
  grep -aq 'keystone-fixed-calibration-v1' ./group-pmp-test-runner || { echo 'Rebuild/deploy fixed calibration runner' >&2; exit 1; }
fi
if [ "${GROUP_PMP_SIGN_REQUEST_DVFS:-}" = direct-energy ] || [ -n "$predict_limits" ]; then
  grep -aq "sign-v2-interpolation-only-20261211" ./group-pmp-test-runner || { echo "Deploy rebuilt interpolation-only runner (20261211)" >&2; exit 1; }
fi
if [ "$calibration" = conditional ]; then
  grep -aq 'conditional-v1' ./group-pmp-test-runner || { echo 'Deploy rebuilt conditional calibration runner' >&2; exit 1; }
fi
grep -aq 'common-sign-energy-pipeline-v2' ./group-pmp-test-runner || { echo 'Deploy rebuilt common energy v2 runner, Master, SDK and driver' >&2; exit 1; }
if [ "$wait_diagnostics" != 0 ]; then
  grep -aq 'sign-wait-path-v2' ./group-pmp-test-runner || { echo 'Deploy v2 private-stack diagnostic runner, Master, Workers and path-trace driver' >&2; exit 1; }
  echo '[sign] Diagnostic-only run: instrumentation affects timing and energy'
fi
if [ "$freq" = ondemand-enclave-idle ] || [ "${GROUP_PMP_SIGN_REQUEST_DVFS:-}" = direct-energy ] || [ "$calibration" != off ]; then
  grep -q 'verify-algo' ./prepare-enclave-power-mode.sh || { echo 'Deploy updated power helper' >&2; exit 1; }
fi
if [ "$profile" = low-high-low ]; then
  grep -aq 'phase_rates_rps' ./group-pmp-test-runner || { echo 'Deploy the rebuilt phased signing runner first' >&2; exit 1; }
fi
if [ "$profile" = phase-750-1000-750 ]; then
  grep -aq 'phase-750-1000-750' ./group-pmp-test-runner || { echo 'Deploy the rebuilt 750/1000/750 signing runner first' >&2; exit 1; }
fi
command -v python3 >/dev/null
if [ -n "$http_bind" ]; then
  grep -aq 'sign-http-v1-20261211' ./group-pmp-test-runner || { echo 'Deploy rebuilt HTTP bridge Host runner' >&2; exit 1; }
  if [ "$workload" != sign ]; then
    grep -aq 'web-short-requests-v1-20261212' ./group-pmp-test-runner || { echo 'Rebuild/deploy Web Host and Master/Worker together' >&2; exit 1; }
  fi
  [ -r "$network_token" ] && [ -r network/gateway.py ] && [ -r network/vendor/h11/__init__.py ] || { echo 'Missing HTTP gateway/token/vendor files' >&2; exit 1; }
  export PYTHONDONTWRITEBYTECODE=1
fi
if [ "$reserves" = auto ]; then
  grep -aq 'sign-reserve-auto-v1' ./group-pmp-test-runner || { echo 'Rebuild/deploy auto-reserve Host and Master' >&2; exit 1; }
fi
if [ "$reserves" != 0 ]; then
  grep -aq 'reserve_published_before_home_sign_finish' ./group-pmp-test-runner || { echo 'Deploy the reserve-aware runner' >&2; exit 1; }
fi
for file in group-pmp-test-runner group-pmp-sign-master.eapp_riscv group-pmp-sign-worker.eapp_riscv eyrie-rt loader.bin core-energy-telemetry.py prepare-enclave-power-mode.sh; do
  [ -r "$file" ] || { echo "Missing $file; rebuild/deploy first" >&2; exit 1; }
done
grep -aq 'keystone-transit-bench-v2' ./group-pmp-test-runner || { echo 'Rebuild/deploy the v2 signing runner' >&2; exit 1; }
mkdir -p "$root"
run=$(mktemp -d "$root/sign-$(date +%Y%m%d-%H%M%S).XXXXXXXX")
if [ -n "$network_model" ]; then
  cp "$network_model" "$run/network-model.csv"
  export GROUP_PMP_SIGN_NETWORK_MODEL=$run/network-model.csv
  sha256sum "$run/network-model.csv" > "$run/network-model.sha256"
fi
if [ -n "$sync_model" ]; then
  [ -r "$sync_model" ] || { echo 'Missing frozen Sync model' >&2; exit 1; }
  cp "$sync_model" "$run/sync-model.csv"
  export GROUP_PMP_SIGN_SYNC_MODEL=$run/sync-model.csv
  sha256sum "$run/sync-model.csv" > "$run/sync-model.sha256"
fi
lock=${GROUP_PMP_RUN_LOCK_DIR:-/tmp/keystone-group-pmp-p10.lock}
mkdir "$lock" 2>/dev/null || { echo 'Another benchmark or stale lock exists; inspect it before retrying' >&2; exit 1; }
printf '%s\n' "$$" > "$lock/pid"
power=0 telemetry_pid= network_pid= network_dir= phase=driver-setup
echo "[sign] mode=$mode cpu_freq=$freq results=$run"
export GROUP_PMP_CPU_FREQ_STATE=$run/cpufreq-original.state
report_failure() {
  echo "[sign][ERROR] phase=$phase results=$run" >&2
  for log in driver-reload.log environment.log telemetry.log; do
    if [ -s "$run/$log" ]; then
      echo "[sign][ERROR] $log:" >&2
      tail -n 40 "$run/$log" >&2
    fi
  done
}
cleanup() {
  failed=0
  if [ -n "$network_pid" ]; then
    kill "$network_pid" 2>/dev/null || true
    wait "$network_pid" 2>/dev/null || true
  fi
  if [ -n "$network_dir" ]; then
    rm -f "$network_dir/service.sock"
    rmdir "$network_dir" || failed=1
  fi
  if [ -n "$telemetry_pid" ]; then
    kill "$telemetry_pid" 2>/dev/null || true
    wait "$telemetry_pid" || failed=1
  fi
  if [ "$power" = 1 ]; then sh ./prepare-enclave-power-mode.sh stop "$run" >> "$run/driver-reload.log" 2>&1 || failed=1; fi
  if [ -f "$GROUP_PMP_CPU_FREQ_STATE" ]; then sh ./prepare-aes-benchmark-env.sh restore || failed=1; fi
  rm -f "$lock/pid"
  rmdir "$lock" || failed=1
  return "$failed"
}
trap 'status=$?; trap - EXIT; cleanup || status=1; if [ "$status" -ne 0 ]; then report_failure; fi; exit "$status"' EXIT
trap 'exit 130' INT TERM HUP
# Both baseline and experimental reloads own the same helper session lock.
# This proves lock ownership; driver flags still determine feature activation.
export GROUP_PMP_ENCLAVE_POWER_SESSION=$run
if [ "$freq" = ondemand-enclave ] || [ "${GROUP_PMP_SIGN_REQUEST_DVFS:-}" = direct-energy ] || [ "$freq" = ondemand-enclave-idle ] || [ "$calibration" != off ]; then
  power=1
  action=start
  [ "$freq" = ondemand-enclave ] || action=start-algo
  sh ./prepare-enclave-power-mode.sh "$action" "$run" > "$run/driver-reload.log" 2>&1
  export GROUP_PMP_ENERGY_IDLE_STATS=/proc/keystone_lease_idle_stats
  export GROUP_PMP_ENERGY_IDLE_EVENTS=/proc/keystone_lease_idle_events
  export GROUP_PMP_ENERGY_DVFS_STATS=/sys/module/keystone_driver/parameters/lease_cpufreq_stats
else
  power=1
  sh ./prepare-enclave-power-mode.sh start-baseline "$run" > "$run/driver-reload.log" 2>&1
fi
export GROUP_PMP_ENERGY_LEASE_STATS=/sys/module/keystone_driver/parameters/lease_wait_stats
phase=driver-revision
[ "$(cat /sys/module/keystone_driver/parameters/lease_event_delivery 2>/dev/null)" = process-drain-v2 ] || {
  echo 'Deploy rebuilt process-drain-v2 keystone-driver before testing' >&2
  exit 1
}
phase=frequency-setup
sh ./prepare-aes-benchmark-env.sh apply > "$run/environment.log" 2>&1
phase=isolation-setup
sh ./prepare-3w1hm-isolation.sh apply >> "$run/environment.log" 2>&1
{ date -u; uname -a; cat /proc/cmdline; cat /proc/sys/kernel/random/boot_id;
  echo "mode=$mode workers=$workers requests=$requests interval_us=$interval burst=$burst input_bytes=$bytes rounds=$rounds cpu_freq=$freq sync_marker=$sync_marker arrival_profile=$profile request_scheduler=$scheduler wait_diagnostics=$wait_diagnostics";
  echo "enclave_scheduler=$enclave_scheduler scheduler_fixed_slice_us=$fixed_slice_us";
  echo "calibration=$calibration power_source=external-meter-required";
  echo "preplay_prediction_deadlines_ms=$predict_limits";
  echo "backlog_beta=$backlog_beta backlog_start=$backlog_start";
  echo 'meter_scope=whole-board; no external network or USB storage required';
  for name in lease_cpufreq lease_wait_accounting lease_idle_manage lease_path_trace lease_event_delivery; do
    path=/sys/module/keystone_driver/parameters/$name
    if [ -r "$path" ]; then printf '%s=' "$name"; cat "$path"; fi
  done
} >> "$run/environment.log"
sha256sum group-pmp-test-runner group-pmp-sign-master.eapp_riscv group-pmp-sign-worker.eapp_riscv eyrie-rt loader.bin run-sign-service.sh > "$run/artifacts.sha256"
phase=telemetry-setup
python3 ./core-energy-telemetry.py capture "$run" --interval-ms "$sample_ms" > "$run/telemetry.log" 2>&1 &
telemetry_pid=$!
ready_wait=0
while [ ! -f "$run/cpu-telemetry.ready" ]; do
  kill -0 "$telemetry_pid" 2>/dev/null && [ "$ready_wait" -lt 10 ] || { echo 'Telemetry startup failed' >&2; exit 1; }
  sleep 1
  ready_wait=$((ready_wait + 1))
done
snapshot() {
  for path in /proc/keystone_lease_idle_stats /sys/module/keystone_driver/parameters/lease_wait_stats /sys/module/keystone_driver/parameters/lease_cpufreq_stats; do
    if [ -r "$path" ]; then cat "$path" > "$run/$1-$(basename "$path").csv"; fi
  done
}
round=1
if [ "$sync_marker" = pulse ]; then
  phase=pre-marker
  ./group-pmp-test-runner --energy-sync-marker pre "$run/sync-markers.csv"
  sleep 5
fi
while [ "$round" -le "$rounds" ]; do
  phase=round-$round
  sleep "$gap"
  snapshot "r$round-before"
  if [ -n "$sync_model" ]; then sha256sum -c "$run/sync-model.sha256" > "$run/r$round-model-check.log"; fi
  if [ -n "$predict_limits" ]; then
    phase=prediction-round-$round
    sha256sum -c "$run/artifacts.sha256" > "$run/r$round-artifact-check.log"
    : > "$run/r$round-predictions.sha256"
    for limit in $predict_limits; do
      ./group-pmp-test-runner --sign-predict "$workers" "$requests" "$interval" "$burst" "$bytes" \
        "$limit" "$percentile" "$window_ms" "$run/r$round"
      sha256sum "$run/r$round-preplay-d${limit}ms.csv" >> "$run/r$round-predictions.sha256"
    done
    echo "[sign] preplay snapshots saved: round=$round D_ms=$predict_limits"
  fi
  phase=round-$round
  if [ -n "$http_bind" ]; then
    network_dir=$(mktemp -d /tmp/sign-http.XXXXXXXX)
    export GROUP_PMP_SIGN_NETWORK_SOCKET=$network_dir/service.sock
    if [ -n "$network_model" ]; then sha256sum -c "$run/network-model.sha256"; fi
    python3 network/gateway.py --bind "$http_bind" --port "$http_port" \
      --socket "$GROUP_PMP_SIGN_NETWORK_SOCKET" --token-file "$network_token" \
      --output "$run/r$round-http.json" > "$run/r$round-http.log" 2>&1 &
    network_pid=$!
    sleep 1
    if ! kill -0 "$network_pid" 2>/dev/null; then
      tail -n 40 "$run/r$round-http.log" >&2
      echo '[sign-http] gateway startup failed before enclave execution' >&2
      exit 1
    fi
    echo "[sign-http] waiting for Ubuntu client on http://$http_bind:$http_port (round $round)"
  fi
  if ! ./group-pmp-test-runner --sign-service "$workers" "$requests" "$interval" "$burst" "$bytes" "$run/r$round" "$mode" "$@" > "$run/r$round.log" 2>&1; then
    if [ "$wait_diagnostics" != 0 ] && [ -r /proc/keystone_path_trace ]; then
      cat /proc/keystone_path_trace > "$run/r$round-wait-driver.csv"
    fi
    tail -n 40 "$run/r$round.log" >&2
    exit 1
  fi
  if [ -n "$network_pid" ]; then
    wait "$network_pid" || { tail -n 40 "$run/r$round-http.log" >&2; exit 1; }
    network_pid=
    rmdir "$network_dir"
    network_dir=
    unset GROUP_PMP_SIGN_NETWORK_SOCKET
  fi
  snapshot "r$round-after"
  if [ -n "$sync_model" ]; then sha256sum -c "$run/sync-model.sha256" >> "$run/r$round-model-check.log"; fi
  if [ -n "$predict_limits" ]; then
    sha256sum -c "$run/r$round-predictions.sha256" > "$run/r$round-prediction-check.log"
    sha256sum -c "$run/artifacts.sha256" >> "$run/r$round-artifact-check.log"
  fi
  if [ "$calibration" != off ]; then
    sh ./prepare-enclave-power-mode.sh verify-algo "$run" >> "$run/driver-reload.log" 2>&1
  fi
  if [ "$wait_diagnostics" != 0 ]; then
    cat /proc/keystone_path_trace > "$run/r$round-wait-driver.csv"
  fi
  kill -0 "$telemetry_pid" 2>/dev/null || { echo 'Telemetry stopped during test' >&2; exit 1; }
  echo "[sign] round=$round complete: $run/r$round.meta"
  sed -n '/^p95_ns=/p; /^slo_on_time_ratio=/p; /^slo_met=/p' "$run/r$round.meta"
  round=$((round + 1))
done
sleep "$gap"
if [ "$sync_marker" = pulse ]; then
  phase=post-marker
  ./group-pmp-test-runner --energy-sync-marker post "$run/sync-markers.csv"
fi
phase=cleanup
echo "[sign] COMPLETE results=$run"
