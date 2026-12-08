# Sourced before the cipher/positional parser. Options must precede --cipher.
while [ "$#" -gt 0 ]; do
  case "$1" in
    --enclaves)
      [ "$#" -ge 2 ] || { echo '--enclaves requires an exact Worker count' >&2; exit 2; }
      GROUP_PMP_BENCH_ONLY_WORKERS=$2; shift 2 ;;
    --worker-cores)
      [ "$#" -ge 2 ] || { echo '--worker-cores requires 1, 2 or 3' >&2; exit 2; }
      GROUP_PMP_WORKER_CORES=$2; shift 2 ;;
    --energy-dir)
      [ "$#" -ge 2 ] || { echo '--energy-dir requires an absolute directory' >&2; exit 2; }
      GROUP_PMP_ENERGY_DIR=$2; shift 2 ;;
    --order)
      [ "$#" -ge 2 ] || exit 2
      GROUP_PMP_ENERGY_ORDER=$2; shift 2 ;;
    --gap-seconds)
      [ "$#" -ge 2 ] || exit 2
      GROUP_PMP_ENERGY_GAP_SECONDS=$2; shift 2 ;;
    *) break ;;
  esac
done
case "${GROUP_PMP_ENERGY_ORDER:-random}" in random|sequential) ;; *) echo 'Invalid --order' >&2; exit 2 ;; esac
case "${GROUP_PMP_ENERGY_GAP_SECONDS:-0}" in 0|[1-9]|[1-9][0-9]|[1-5][0-9][0-9]|600) ;; *) echo 'Invalid --gap-seconds (0..600)' >&2; exit 2 ;; esac
if [ -n "${GROUP_PMP_ENERGY_ORDER:-}${GROUP_PMP_ENERGY_GAP_SECONDS:-}" ]; then
  [ -n "${GROUP_PMP_ENERGY_DIR:-}" ] || { echo 'Order/gap options require --energy-dir' >&2; exit 2; }
  export GROUP_PMP_ENERGY_ORDER=${GROUP_PMP_ENERGY_ORDER:-random}
  export GROUP_PMP_ENERGY_GAP_SECONDS=${GROUP_PMP_ENERGY_GAP_SECONDS:-0}
  if [ "${GROUP_PMP_ENERGY_OPTIONS_TEST:-0}" != 1 ]; then
    grep -aq 'keystone-energy-capture-v1' ./group-pmp-test-runner || {
      echo '[core-energy] stale runner; rebuild for order/gap support' >&2; exit 1;
    }
  fi
fi
if [ "${GROUP_PMP_BENCH_ONLY_WORKERS+x}" = x ]; then
  case "$GROUP_PMP_BENCH_ONLY_WORKERS" in
    [1-9]|1[0-5]) ;; *) echo '--enclaves must be an integer from 1 to 15' >&2; exit 2 ;;
  esac
  export GROUP_PMP_BENCH_ONLY_WORKERS
  if [ "${GROUP_PMP_ENERGY_OPTIONS_TEST:-0}" != 1 ]; then
    grep -aq 'keystone-bench-exact-workers-v1' ./group-pmp-test-runner || {
      echo '[core-energy] stale runner; rebuild and redeploy for --enclaves support' >&2; exit 1;
    }
  fi
fi

# Call after each launcher's positional max-worker validation (also in sweep).
core_energy_size_boundary() {
  [ -n "${GROUP_PMP_ENERGY_SESSION_DIR:-}" ] || return 0
  echo "[core-energy] size boundary: $1; outside measurement"
  python3 ./core-energy-telemetry.py gap "$GROUP_PMP_ENERGY_SESSION_DIR" \
    --seconds "${GROUP_PMP_ENERGY_BOUNDARY_GAP_SECONDS:-10}" --label "before-size-$1"
}

core_energy_select_workers() {
  worker_first=1; worker_last=$1; worker_rows=$1; worker_label=1..$1
  if [ -n "${GROUP_PMP_BENCH_ONLY_WORKERS:-}" ]; then
    [ "$GROUP_PMP_BENCH_ONLY_WORKERS" -le "$1" ] || {
      echo '--enclaves exceeds max-enclaves' >&2; exit 2;
    }
    worker_first=$GROUP_PMP_BENCH_ONLY_WORKERS
    worker_last=$worker_first; worker_rows=1; worker_label=$worker_first
  fi
  worker_range=$worker_first-$worker_last
}
case "${GROUP_PMP_WORKER_CORES:-3}" in
  1|2|3) ;; *) echo 'Worker core count must be 1, 2 or 3' >&2; exit 2 ;;
esac
if [ -n "${GROUP_PMP_WORKER_CORES:-}${GROUP_PMP_ENERGY_DIR:-}" ]; then
  export GROUP_PMP_WORKER_CORES=${GROUP_PMP_WORKER_CORES:-3}
  if [ -z "${GROUP_PMP_ENERGY_SUITE:-}" ]; then
    case "$0" in
      *run-p10-mixed-scaling.sh) GROUP_PMP_ENERGY_SUITE=sqlite ;;
      *run-fio-enclave-scaling.sh) GROUP_PMP_ENERGY_SUITE=fio ;;
      *run-rv8-enclave-scaling.sh) GROUP_PMP_ENERGY_SUITE=rv8 ;;
      *run-secure-kv-enclave-scaling.sh) GROUP_PMP_ENERGY_SUITE=secure-kv ;;
    esac
    export GROUP_PMP_ENERGY_SUITE
  fi
  export GROUP_PMP_ENERGY_DIR=${GROUP_PMP_ENERGY_DIR:-/core-energy/$GROUP_PMP_ENERGY_SUITE-c$GROUP_PMP_WORKER_CORES-$(date +%Y%m%d-%H%M%S)-$$}
  case "$GROUP_PMP_ENERGY_DIR" in /*) ;; *) echo '--energy-dir must be absolute' >&2; exit 2 ;; esac
  mkdir -p "$GROUP_PMP_ENERGY_DIR/results"
  export GROUP_PMP_SQLITE_OUTPUT_DIR=${GROUP_PMP_SQLITE_OUTPUT_DIR:-$GROUP_PMP_ENERGY_DIR/results}
  export FIO_ENCLAVE_OUTPUT_DIR=${FIO_ENCLAVE_OUTPUT_DIR:-$GROUP_PMP_ENERGY_DIR/results}
  export GROUP_PMP_RV8_OUTPUT_DIR=${GROUP_PMP_RV8_OUTPUT_DIR:-$GROUP_PMP_ENERGY_DIR/results}
  export KV_ENCLAVE_OUTPUT_DIR=${KV_ENCLAVE_OUTPUT_DIR:-$GROUP_PMP_ENERGY_DIR/results}
  if [ "${GROUP_PMP_ENERGY_OPTIONS_TEST:-0}" != 1 ]; then
    grep -aq 'keystone-core-energy-window-v2' ./group-pmp-test-runner || {
      echo '[core-energy] stale runner; rebuild and redeploy before using core limits' >&2; exit 1;
    }
  fi
  echo "[core-energy] suite=$GROUP_PMP_ENERGY_SUITE worker_core_limit=$GROUP_PMP_WORKER_CORES host_master_cpu=0 leased_cpus=1-3 output=$GROUP_PMP_ENERGY_DIR"
  echo '[core-energy] external whole-board meter required; no estimated watts; use recorded sync markers to align relative meter time'
fi
