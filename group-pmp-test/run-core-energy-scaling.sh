#!/bin/sh
set -eu
cd "$(dirname "$0")"
usage() {
  echo "usage: $0 [--mode sync|async|both] [--enclaves N] sqlite|fio|rv8|secure-kv 1|2|3|all [max-enclaves=9] [rounds=3] [size=sweep] [cache=cold] [cipher=aes-ecb-128] [output-root=/core-energy]" >&2
  echo 'Default mode is both (Sync then Async); sync/async runs only that mode. N=1..max-enclaves.' >&2
  echo '--enclaves N tests only that Worker count (1..max-enclaves); no extra N=1 baseline run.' >&2
  echo 'Power options: --order sequential|random (sequential), --gap-seconds 0..600 (5), --sync-marker pulse|none (pulse).' >&2
  echo 'CPU logging: --cpu-sample-ms 100..60000 (1000); --boundary-gap-seconds 0..600 (10).' >&2
  echo 'CPU frequency: --cpu-freq ondemand|ondemand-enclave|ondemand-enclave-algo|max|KHZ (default ondemand).' >&2
  echo '--calibration fixed: Async SQLite, 3 lanes/3 Workers, explicit fixed OPP; matched N/Y/Y driver, progress only, no frequency controller.' >&2
  echo '--block-latency on|off: default off; fixed SQLite calibration only; separate diagnostic buffer-batch timing, NOT formal energy data.' >&2
  echo 'ondemand-enclave-algo: Async SQLite only; calibrated energy-only byte-progress adapter, common energy scheduler, shared OPP control inside each window.' >&2
  echo 'ondemand-enclave reloads the driver with lease DVFS + wait/idle evidence enabled; restores baseline driver on exit.' >&2
  echo 'The selected frequency policy applies to the entire session; original settings restored on exit.' >&2
  echo 'Start meter recording before this command; stop after the post marker. Markers/gaps are outside measured windows.' >&2
  echo 'all core counts means CPU1, CPU1-2, CPU1-3, not power-off. Host/Master remain CPU0.' >&2
}
mode=both
only_enclaves=
order=sequential
gap=5
sync_marker=pulse
cpu_sample_ms=1000
boundary_gap=10
cpu_freq=ondemand
calibration=off
block_latency=off
while [ "$#" -gt 0 ]; do
  case "$1" in
    --mode)
      [ "$#" -ge 2 ] || { usage; exit 2; }
      mode=$2; shift 2 ;;
    --mode=*) mode=${1#--mode=}; shift ;;
    --cpu-freq)
      [ "$#" -ge 2 ] || { usage; exit 2; }
      cpu_freq=$2; shift 2 ;;
    --cpu-freq=*) cpu_freq=${1#--cpu-freq=}; shift ;;
    --calibration)
      [ "$#" -ge 2 ] || { usage; exit 2; }
      calibration=$2; shift 2 ;;
    --block-latency)
      [ "$#" -ge 2 ] || { usage; exit 2; }
      block_latency=$2; shift 2 ;;
    --enclaves)
      [ "$#" -ge 2 ] || { usage; exit 2; }
      only_enclaves=$2
      case "$only_enclaves" in [1-9]|1[0-5]) ;; *) usage; exit 2 ;; esac
      shift 2 ;;
    --enclaves=*)
      only_enclaves=${1#--enclaves=}
      case "$only_enclaves" in [1-9]|1[0-5]) ;; *) usage; exit 2 ;; esac
      shift ;;
    --cpu-sample-ms|--boundary-gap-seconds)
      [ "$#" -ge 2 ] || { usage; exit 2; }
      case "$1" in --cpu-sample-ms) cpu_sample_ms=$2 ;; *) boundary_gap=$2 ;; esac
      shift 2 ;;
    --order|--gap-seconds|--sync-marker)
      [ "$#" -ge 2 ] || { usage; exit 2; }
      case "$1" in --order) order=$2 ;; --gap-seconds) gap=$2 ;; --sync-marker) sync_marker=$2 ;; esac
      shift 2 ;;
    -h|--help) usage; exit 0 ;;
    --) shift; break ;;
    -*) usage; exit 2 ;;
    *) break ;;
  esac
done
case "$mode" in
  both) modes='sync async' ;;
  sync|async) modes=$mode ;;
  *) usage; exit 2 ;;
esac
case "$order" in sequential|random) ;; *) usage; exit 2 ;; esac
case "$gap" in 0|[1-9]|[1-9][0-9]|[1-5][0-9][0-9]|600) ;; *) usage; exit 2 ;; esac
case "$sync_marker" in pulse|none) ;; *) usage; exit 2 ;; esac
case "$cpu_sample_ms:$boundary_gap" in *[!0-9:]*|:*|*:) usage; exit 2 ;; esac
[ "$cpu_sample_ms" -ge 100 ] && [ "$cpu_sample_ms" -le 60000 ] &&
  [ "$boundary_gap" -ge 0 ] && [ "$boundary_gap" -le 600 ] || { usage; exit 2; }
[ "$#" -ge 2 ] && [ "$#" -le 8 ] || { usage; exit 2; }
suite=$1; core_set=$2; n=${3:-9}; rounds=${4:-3}; size=${5:-sweep}
cache=${6:-cold}; cipher=${7:-aes-ecb-128}; root=${8:-/core-energy}
case "$suite" in sqlite|fio|rv8|secure-kv) ;; *) usage; exit 2 ;; esac
case "$core_set" in all) core_set='1 2 3' ;; 1|2|3) ;; *) usage; exit 2 ;; esac
case "$n:$rounds" in *[!0-9:]*|:*|*:) usage; exit 2 ;; esac
[ "$n" -ge 1 ] && [ "$n" -le 15 ] && [ "$rounds" -ge 1 ] && [ "$rounds" -le 20 ] || { usage; exit 2; }
worker_selection=1..$n
if [ -n "$only_enclaves" ]; then
  [ "$only_enclaves" -le "$n" ] || { echo '--enclaves exceeds max-enclaves' >&2; exit 2; }
  worker_selection=$only_enclaves
fi
# Selection is explicit for this invocation, never inherited from another run.
unset GROUP_PMP_BENCH_ONLY_WORKERS GROUP_PMP_ENERGY_ORDER GROUP_PMP_ENERGY_GAP_SECONDS
case "$size" in sweep|60MB|100MB|200MB|300MB|400MB|500MB) ;; *) usage; exit 2 ;; esac
case "$cache" in cold|hot) ;; *) usage; exit 2 ;; esac
case "$cipher" in aes-ecb-128|aes-gcm-128|chacha20-poly1305) ;; *) usage; exit 2 ;; esac
case "$root" in /*) ;; *) echo 'output-root must be absolute' >&2; exit 2 ;; esac
# Do not inherit frequency choices or permissive verification from another run.
unset GROUP_PMP_CPU_FREQ_KHZ
unset GROUP_PMP_SQLITE_ENERGY_ALGO GROUP_PMP_LEASE_PATH_TRACE
unset GROUP_PMP_POWER_CALIBRATION
unset GROUP_PMP_SQLITE_BLOCK_LATENCY
unset GROUP_PMP_ENCLAVE_POWER_SESSION GROUP_PMP_ENERGY_IDLE_STATS GROUP_PMP_ENERGY_IDLE_EVENTS GROUP_PMP_ENERGY_DVFS_STATS
export GROUP_PMP_AES_ALLOW_UNFIXED_FREQUENCY=0
case "$cpu_freq" in
  ondemand|ondemand-enclave|ondemand-enclave-algo)
    export GROUP_PMP_CPU_FREQ_MODE=ondemand
    frequency_limits=hardware-min-to-max
    frequency_description='CPU governor=ondemand; hardware frequency range; no frequency lock' ;;
  max)
    export GROUP_PMP_CPU_FREQ_MODE=fixed
    frequency_limits=hardware-max
    frequency_description='CPU governor=performance; locked to hardware maximum' ;;
  *)
    case "$cpu_freq" in ''|0*|*[!0-9]*) usage; exit 2 ;; esac
    [ "${#cpu_freq}" -le 9 ] || { usage; exit 2; }
    export GROUP_PMP_CPU_FREQ_MODE=fixed GROUP_PMP_CPU_FREQ_KHZ=$cpu_freq
    frequency_limits=fixed-khz-$cpu_freq
    frequency_description="CPU governor=performance; fixed frequency ${cpu_freq} kHz" ;;
esac
driver_action=
driver_verify=
case "$cpu_freq" in
  ondemand-enclave-algo)
    [ "$suite:$mode" = sqlite:async ] || { echo '[core-energy] algo requires --mode async and sqlite' >&2; exit 2; }
    export GROUP_PMP_SQLITE_ENERGY_ALGO=paper-energy-v1
    driver_action=start-algo; driver_verify=verify-algo
    frequency_description='full-window P/X batch model; choose one shared OPP per workload, ondemand outside'
    frequency_limits=hardware-min-to-max-energy-only-in-window ;;
  ondemand-enclave) driver_action=start; driver_verify=verify ;;
  ondemand)
    if [ "$suite" = sqlite ]; then driver_action=start-baseline; driver_verify=verify-baseline; fi ;;
esac
case "$calibration" in
  off) ;;
  fixed)
    [ "$suite/$mode/$core_set/$only_enclaves" = sqlite/async/3/3 ] || { usage; exit 2; }
    case "$cpu_freq" in 375000|500000|750000|1500000) ;; *) usage; exit 2 ;; esac
    export GROUP_PMP_POWER_CALIBRATION=fixed-v1
    driver_action=start-algo; driver_verify=verify-algo ;;
  *) usage; exit 2 ;;
esac
case "$block_latency" in
  off) ;;
  on)
    [ "$calibration" = fixed ] || { echo '--block-latency requires --calibration fixed' >&2; exit 2; }
    export GROUP_PMP_SQLITE_BLOCK_LATENCY=1 ;;
  *) usage; exit 2 ;;
esac
if [ "${CORE_ENERGY_DRY_RUN:-0}" = 1 ]; then
  run=$root/DRY-RUN
else
  command -v python3 >/dev/null 2>&1 || { echo '[core-energy] python3 required for CPU evidence' >&2; exit 1; }
  [ -r ./core-energy-telemetry.py ] || { echo '[core-energy] deploy core-energy-telemetry.py' >&2; exit 1; }
  grep -q 'keystone-worker-cpufreq-select-v1' ./prepare-aes-benchmark-env.sh || {
    echo '[core-energy] deploy the updated prepare-aes-benchmark-env.sh with frequency selection support' >&2; exit 1;
  }
  grep -aq 'keystone-energy-capture-v1' ./group-pmp-test-runner || {
    echo '[core-energy] stale runner; rebuild/deploy energy capture v1 first' >&2; exit 1;
  }
  grep -aq 'keystone-lease-wait-window-v1' ./group-pmp-test-runner || {
    echo '[core-energy] stale runner; rebuild/deploy lease-wait window instrumentation' >&2; exit 1;
  }
  if [ "$suite" = sqlite ]; then
    grep -aq 'common-energy-sched-v2' ./group-pmp-test-runner || {
      echo '[core-energy] rebuild common-energy-sched-v2 runner/SM first' >&2; exit 1;
    }
  fi
  if [ "$calibration" = fixed ]; then
    grep -aq 'keystone-fixed-calibration-v1' ./group-pmp-test-runner || {
      echo '[core-energy] rebuild/deploy fixed calibration runner' >&2; exit 1;
    }
  fi
  if [ "$block_latency" = on ]; then
    for artifact in group-pmp-test-runner group-pmp-sqlite-worker.eapp_riscv; do
      grep -aq 'keystone-sqlite-block-latency-v1' "./$artifact" || {
        echo "[core-energy] rebuild/deploy block-latency $artifact" >&2; exit 1;
      }
    done
  fi
  if [ "$cpu_freq" = ondemand-enclave-algo ] || [ "$calibration" = fixed ]; then
    grep -aq 'sqlite-paper-energy-v1' ./group-pmp-test-runner || {
      echo '[core-energy] stale runner; rebuild SQLite paper batch-energy controller' >&2; exit 1;
    }
    for artifact in group-pmp-test-runner group-pmp-sqlite-worker.eapp_riscv; do
      grep -aq 'keystone-sqlite-energy-r6-adapter-v1' "./$artifact" || {
        echo "[core-energy] stale $artifact; rebuild SQLite r6 adapter" >&2; exit 1;
      }
    done
  fi
  lease_parameter=/sys/module/keystone_driver/parameters/lease_wait_accounting
  lease_stats=/sys/module/keystone_driver/parameters/lease_wait_stats
  if [ -z "$driver_action" ]; then
    [ -w "$lease_parameter" ] && [ -r "$lease_stats" ] || {
    echo '[core-energy] load rebuilt keystone-driver.ko with HSM lease-wait counters; scripts alone are insufficient' >&2; exit 1;
    }
  fi
  mkdir -p "$root"
  run=$(mktemp -d "$root/$suite-$(date +%Y%m%d-%H%M%S).XXXXXXXX")
  { date -u; uname -a; cat /proc/cmdline; cat /proc/mounts;
    sha256sum ./group-pmp-test-runner ./group-pmp-sqlite-master.eapp_riscv ./group-pmp-sqlite-worker.eapp_riscv;
    echo "suite=$suite mode=$mode cores=$core_set max_enclaves=$n worker_enclaves=$worker_selection rounds=$rounds size=$size cache=$cache cipher=$cipher";
    echo "order=$order gap_seconds=$gap sync_marker=$sync_marker marker_cpu=0 marker_settle_seconds=5";
    echo "cpu_sample_ms=$cpu_sample_ms boundary_gap_seconds=$boundary_gap telemetry_cpu=0";
    echo "cpu_frequency_selection=$cpu_freq cpu_frequency_mode=$GROUP_PMP_CPU_FREQ_MODE frequency_limits=$frequency_limits requested_khz=${GROUP_PMP_CPU_FREQ_KHZ:-none} scope=shared-policy-including-host";
    echo "sqlite_energy_adapter=${GROUP_PMP_SQLITE_ENERGY_ALGO:-disabled} driver_action=${driver_action:-unchanged} scheduler=common-energy-sched-v2";
    echo "calibration=$calibration power_source=external-meter-required";
    echo "block_latency=$block_latency response_unit=internal-buffer-batch";
    if [ "$block_latency" = on ]; then echo 'energy_comparison_eligible=0'; fi
    cat /proc/sys/kernel/random/boot_id;
    echo 'meter_scope=external-whole-board-input; unused leased cores are not claimed powered off';
  } > "$run/environment.txt"
fi
export GROUP_PMP_ENERGY_SESSION_DIR=$run
export GROUP_PMP_ENERGY_BOUNDARY_GAP_SECONDS=$boundary_gap
telemetry_pid=
lease_previous=
power_session=0
frequency_state=$run/cpufreq-original.state
stop_telemetry() {
  if [ -n "$telemetry_pid" ]; then
    kill "$telemetry_pid" 2>/dev/null || true
    wait "$telemetry_pid" || return 1
    telemetry_pid=
  fi
}
cleanup() {
  cleanup_status=0
  stop_telemetry || true
  if [ -n "$lease_previous" ]; then
    printf '%s\n' "$lease_previous" > "$lease_parameter" || {
      echo '[core-energy] could not restore lease accounting switch' >&2
      cleanup_status=1
    }
  fi
  if [ "$power_session" = 1 ]; then
    sh ./prepare-enclave-power-mode.sh stop "$run" >> "$run/driver-reload.log" 2>&1 || {
      echo "[core-energy] DRIVER RECOVERY REQUIRED: inspect $run/driver-reload.log; baseline tests are blocked" >&2
      cleanup_status=1
    }
  fi
  if [ -f "$frequency_state" ]; then
    GROUP_PMP_CPU_FREQ_STATE=$frequency_state sh ./prepare-aes-benchmark-env.sh restore || {
      echo '[core-energy] failed to restore CPU frequency settings; original state retained' >&2
      cleanup_status=1
    }
  fi
  return "$cleanup_status"
}
trap 'status=$?; trap - EXIT; cleanup || status=1; exit "$status"' EXIT
trap 'exit 130' INT TERM
if [ "${CORE_ENERGY_DRY_RUN:-0}" != 1 ]; then
  if [ -n "$driver_action" ]; then
    [ -r ./prepare-enclave-power-mode.sh ] || { echo '[core-energy] deploy prepare-enclave-power-mode.sh' >&2; exit 1; }
    grep -aq 'keystone-lease-idle-window-v1' ./group-pmp-test-runner || {
      echo '[core-energy] rebuild runner with idle boundary snapshots' >&2; exit 1;
    }
    [ -r ./lease-idle-evidence.py ] || { echo '[core-energy] deploy lease-idle-evidence.py' >&2; exit 1; }
    power_session=1
    export GROUP_PMP_ENCLAVE_POWER_SESSION=$run
    sh ./prepare-enclave-power-mode.sh "$driver_action" "$run" > "$run/driver-reload.log" 2>&1 || {
      cat "$run/driver-reload.log" >&2; exit 1;
    }
    cat "$run/driver-enabled.txt" >> "$run/environment.txt"
    # Baseline reload disables idle management, so its proc entries do not exist.
    case "$driver_action" in
      start|start-algo)
        export GROUP_PMP_ENERGY_IDLE_STATS=/proc/keystone_lease_idle_stats
        export GROUP_PMP_ENERGY_IDLE_EVENTS=/proc/keystone_lease_idle_events
        export GROUP_PMP_ENERGY_DVFS_STATS=/sys/module/keystone_driver/parameters/lease_cpufreq_stats ;;
    esac
  fi
  if ! GROUP_PMP_CPU_FREQ_STATE=$frequency_state sh ./prepare-aes-benchmark-env.sh apply > "$run/cpufreq-setup.log" 2>&1; then
    cat "$run/cpufreq-setup.log" >&2
    exit 1
  fi
  cat "$run/cpufreq-setup.log"
  cp "$frequency_state" "$run/cpufreq-before.txt"
  if [ "$driver_action" != start-baseline ]; then
    lease_previous=$(cat "$lease_parameter")
    printf 'Y\n' > "$lease_parameter"
  fi
  export GROUP_PMP_ENERGY_LEASE_STATS=$lease_stats
  cat "$lease_stats" > "$run/lease-wait-initial.csv"
  echo 'lease_wait_scope=driver-WFI-wall-residency; not hardware-sleep or CPU-power' >> "$run/environment.txt"
  echo "[core-energy] starting CPU collector: run=$run"
  python3 ./core-energy-telemetry.py capture "$run" --interval-ms "$cpu_sample_ms" > "$run/cpu-telemetry.log" 2>&1 &
  telemetry_pid=$!
  ready_wait=0
  while [ ! -f "$run/cpu-telemetry.ready" ]; do
    kill -0 "$telemetry_pid" 2>/dev/null && [ "$ready_wait" -lt 10 ] || {
      echo "[core-energy] CPU collector failed; log=$run/cpu-telemetry.log" >&2
      tail -n 80 "$run/cpu-telemetry.log" >&2 || true
      exit 1
    }
    sleep 1
    ready_wait=$((ready_wait + 1))
  done
fi
echo "[core-energy] suite=$suite mode=$mode worker_cores=$core_set enclaves=$worker_selection rounds=$rounds"
echo "[core-energy] order=$order gap_seconds=$gap sync_marker=$sync_marker run=$run"
echo "[core-energy] $frequency_description"
echo "[core-energy] driver_action=${driver_action:-unchanged} sqlite_energy_adapter=${GROUP_PMP_SQLITE_ENERGY_ALGO:-disabled}"
echo "[core-energy] calibration=$calibration"
echo "[core-energy] block_latency=$block_latency"
if [ "$cpu_freq" = ondemand-enclave ]; then
  echo '[core-energy] ondemand-enclave: lease_cpufreq=1 lease_wait_accounting=1 lease_idle_manage=1; baseline restored on exit'
fi
run_marker() {
  echo "[core-energy] $1 sync marker outside all measurement windows"
  [ "${CORE_ENERGY_DRY_RUN:-0}" != 1 ] || return 0
  ./group-pmp-test-runner --energy-sync-marker "$1" "$run/sync-markers.csv"
}
if [ "$sync_marker" = pulse ]; then
  run_marker pre
  if [ "${CORE_ENERGY_DRY_RUN:-0}" != 1 ]; then sleep 5; fi
fi
for c in $core_set; do
  for m in $modes; do
    dir=$run/cores-$c/$m
    case "$suite" in
      sqlite) set -- ./run-p10-mixed-scaling.sh --worker-cores "$c" --energy-dir "$dir" --cipher "$cipher" sqlite-bench "$m-no-extent" "$n" "$rounds" "$size" "$cache" ;;
      fio) set -- ./run-fio-enclave-scaling.sh --worker-cores "$c" --energy-dir "$dir" --cipher "$cipher" all "$m" "$n" "$rounds" "$size" "$cache" ;;
      rv8) set -- ./run-rv8-enclave-scaling.sh --worker-cores "$c" --energy-dir "$dir" all "$m" "$n" "$rounds" "$size" ;;
      secure-kv) set -- ./run-secure-kv-enclave-scaling.sh --worker-cores "$c" --energy-dir "$dir" --cipher "$cipher" all "$m" "$n" "$rounds" "$size" "$cache" ;;
    esac
    launcher=$1; shift
    set -- "$launcher" --order "$order" --gap-seconds "$gap" "$@"
    if [ -n "$only_enclaves" ]; then
      launcher=$1; shift
      set -- "$launcher" --enclaves "$only_enclaves" "$@"
    fi
    printf '[core-energy] command:'; printf ' %s' "$@"; printf '\n'
    [ "${CORE_ENERGY_DRY_RUN:-0}" != 1 ] || continue
    kill -0 "$telemetry_pid" 2>/dev/null || { echo '[core-energy] CPU collector stopped' >&2; exit 1; }
    python3 ./core-energy-telemetry.py gap "$run" --seconds "$boundary_gap" --label "before-cores-$c-$m"
    (
      # Never inherit another suite/core's output paths or baseline files.
      unset GROUP_PMP_ENERGY_SUITE GROUP_PMP_SQLITE_SYNC_NO_EXTENT_BASELINE_CSV GROUP_PMP_SQLITE_ASYNC_NO_EXTENT_BASELINE_CSV GROUP_PMP_SQLITE_NO_EXTENT_BASELINE_CSV
      export GROUP_PMP_SQLITE_OUTPUT_DIR=$dir/results FIO_ENCLAVE_OUTPUT_DIR=$dir/results
      export GROUP_PMP_RV8_OUTPUT_DIR=$dir/results KV_ENCLAVE_OUTPUT_DIR=$dir/results
      sh "$@"
    )
    sh ./prepare-aes-benchmark-env.sh verify >> "$run/cpufreq-setup.log" 2>&1
  done
done
if [ "$sync_marker" = pulse ]; then run_marker post; fi
if [ "${CORE_ENERGY_DRY_RUN:-0}" != 1 ]; then
  kill -0 "$telemetry_pid" 2>/dev/null || { echo '[core-energy] CPU collector stopped' >&2; exit 1; }
  stop_telemetry
  python3 ./core-energy-telemetry.py summarize "$run"
  if [ -n "$driver_verify" ]; then
    sh ./prepare-enclave-power-mode.sh "$driver_verify" "$run"
  fi
  if [ "$cpu_freq" = ondemand-enclave ] || [ "$cpu_freq" = ondemand-enclave-algo ] || [ "$calibration" = fixed ]; then
    python3 ./lease-idle-evidence.py "$run"
  fi
fi
if [ "${CORE_ENERGY_DRY_RUN:-0}" != 1 ] && command -v python3 >/dev/null 2>&1; then
  python3 ./summarize-core-energy.py "$run"
fi
echo "[core-energy] complete: $run"
