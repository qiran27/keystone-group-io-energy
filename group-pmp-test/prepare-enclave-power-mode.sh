#!/bin/sh
# keystone-enclave-power-mode-v1; invoked only by the outer energy session.
set -eu
action=${1:?start|start-baseline|stop|verify|verify-baseline}
run=${2:?session-directory}
lock=/run/keystone-enclave-power.lock
params=/sys/module/keystone_driver/parameters
module=/lib/modules/$(uname -r)/kernel/drivers/keystone-driver/keystone-driver.ko
fail() { echo "[enclave-power] $*" >&2; exit 1; }
load() {
  enabled=$1
  set --
  while IFS='=' read -r key value; do
    [ -n "$key" ] || continue
    set -- "$@" "$key=$value"
  done < "$run/driver-preserved-parameters.txt"
  floor=$enabled
  [ "$action" != start-algo ] || floor=0
  trace=0
  [ "$action" = stop ] || trace=${GROUP_PMP_LEASE_PATH_TRACE:-0}
  case "$trace" in 0|1) ;; *) fail 'invalid path trace switch' ;; esac
  if [ "$trace" = 1 ]; then
    grep -aq 'lease_path_trace' "$module" || fail 'module lacks READY/ACK diagnostics; rebuild it'
    set -- "$@" lease_path_trace=1
  fi
  insmod "$module" "$@" lease_cpufreq="$floor" lease_wait_accounting="$enabled" lease_idle_manage="$enabled"
}
case "$action" in
  start|start-baseline|start-algo)
    enabled=1
    [ "$action" != start-baseline ] || enabled=0
    [ -r "$module" ] || fail "missing module: $module"
    grep -aq 'lease_idle_manage' "$module" || fail 'module lacks idle management; rebuild and deploy it'
    mkdir "$lock" 2>/dev/null || fail "another session or recovery lock exists: $lock"
    printf '%s\n' "$run" > "$lock/session"
    : > "$run/driver-preserved-parameters.txt"
    # Keep board-specific parameters, but never carry isolation verification
    # across a reload. The existing isolation helper must verify it again.
    for key in worker_release_timeout_ms lease_cpufreq_sample_ms lease_cpufreq_up_threshold lease_cpufreq_down_samples; do
      if [ -r "$params/$key" ]; then
        value=$(cat "$params/$key")
        case "$value" in ''|*[!0-9]*) fail "invalid numeric parameter: $key" ;; esac
        printf '%s=%s\n' "$key" "$value" >> "$run/driver-preserved-parameters.txt"
      fi
    done
    if [ -d /sys/module/keystone_driver ]; then
      if ! rmmod keystone_driver; then
        rm -f "$lock/session"
        rmdir "$lock"
        fail 'driver is busy; stop all enclave users and release leases; never force removal'
      fi
    fi
    touch "$run/driver-reload-owned"
    load "$enabled" || fail 'driver load failed; outer cleanup will attempt baseline recovery'
    case "$action" in
      start-algo) sh "$0" verify-algo "$run" ;;
      start) sh "$0" verify "$run" ;;
      *) sh "$0" verify-baseline "$run" ;;
    esac
    if [ "${GROUP_PMP_LEASE_PATH_TRACE:-0}" = 1 ]; then
      [ "$(cat "$params/lease_path_trace")" = Y ] && [ -r /proc/keystone_path_trace ] || fail 'path trace not enabled'
    fi
    sha256sum "$module" > "$run/driver-module.sha256"
    ;;
  verify|verify-baseline|verify-algo)
    expected=Y
    [ "$action" != verify-baseline ] || expected=N
    [ "$(cat "$lock/session")" = "$run" ] || fail 'session lock mismatch'
    for key in lease_cpufreq lease_wait_accounting lease_idle_manage; do
      want=$expected
      [ "$action:$key" != verify-algo:lease_cpufreq ] || want=N
      [ "$(cat "$params/$key")" = "$want" ] || fail "$key must be $want"
    done
    if [ "$expected" = Y ]; then
      [ -r /proc/keystone_lease_idle_stats ] && [ -r /proc/keystone_lease_idle_events ] || fail 'idle evidence interfaces missing'
    fi
    for key in lease_cpufreq lease_wait_accounting lease_idle_manage; do
      printf '%s=%s\n' "$key" "$(cat "$params/$key")"
    done > "$run/driver-enabled.txt"
    ;;
  stop)
    [ -f "$lock/session" ] || exit 0
    [ "$(cat "$lock/session")" = "$run" ] || fail 'refusing to touch another session'
    if [ -f "$run/driver-reload-owned" ]; then
      if [ -d /sys/module/keystone_driver ]; then
        rmmod keystone_driver || fail "driver still busy; recovery lock retained. Stop workloads, then: sh $0 stop '$run'"
      fi
      load 0 || fail 'baseline reload failed; recovery lock retained'
      [ "$(cat "$params/lease_cpufreq")" = N ] &&
        [ "$(cat "$params/lease_idle_manage")" = N ] || fail 'baseline switch verification failed'
      rm -f "$run/driver-reload-owned"
    fi
    rm -f "$lock/session"
    rmdir "$lock"
    ;;
  *) fail 'unknown action' ;;
esac
