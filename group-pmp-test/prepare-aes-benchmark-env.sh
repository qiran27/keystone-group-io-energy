#!/bin/sh
set -eu

# keystone-worker-cpufreq-v2
# keystone-worker-cpufreq-ondemand-v1 (v2 callers remain compatible)
# keystone-worker-cpufreq-select-v1
helper_version=4

action=${1:-apply}
allow_unfixed=${GROUP_PMP_AES_ALLOW_UNFIXED_FREQUENCY:-0}
state_file=${GROUP_PMP_CPU_FREQ_STATE:-/tmp/group-pmp-worker-cpufreq.state}
cpufreq_root=${GROUP_PMP_CPUFREQ_ROOT:-/sys/devices/system/cpu/cpufreq}
verbose=${GROUP_PMP_AES_ENV_VERBOSE:-0}
frequency_mode=${GROUP_PMP_CPU_FREQ_MODE:-fixed}
requested_khz=${GROUP_PMP_CPU_FREQ_KHZ:-}

fail()
{
  echo "[AES-ENV][ERROR] $*" >&2
  exit 1
}

# Prevent an experimental driver/session from silently contaminating the
# ordinary max-frequency benchmark. Restore remains available for recovery.
if [ "$action" != restore ]; then
  active=0
  for key in lease_cpufreq lease_idle_manage; do
    file=/sys/module/keystone_driver/parameters/$key
    if [ -r "$file" ] && [ "$(cat "$file")" = Y ]; then active=1; fi
  done
  if [ "$active" = 1 ] || [ -d /run/keystone-enclave-power.lock ]; then
    session=${GROUP_PMP_ENCLAVE_POWER_SESSION:-}
    [ -n "$session" ] && [ -r /run/keystone-enclave-power.lock/session ] &&
      [ "$(cat /run/keystone-enclave-power.lock/session)" = "$session" ] ||
      fail 'experimental lease driver/session active; use --cpu-freq ondemand-enclave or recover the baseline driver first'
  fi
fi

case "$frequency_mode" in
  fixed) target_governor=performance ;;
  ondemand)
    target_governor=ondemand
    # Energy evidence must not silently accept an unapplied policy.
    allow_unfixed=0 ;;
  *) fail "unsupported CPU frequency mode: $frequency_mode" ;;
esac
if [ -n "$requested_khz" ]; then
  [ "$frequency_mode" = fixed ] || fail 'explicit frequency requires fixed mode'
  case "$requested_khz" in ''|0*|*[!0-9]*) fail 'frequency must be a positive integer in kHz' ;; esac
  [ "${#requested_khz}" -le 9 ] || fail 'frequency value is too large'
  allow_unfixed=0
fi

policy_targets()
{
  max=$(read_setting "$policy/cpuinfo_max_freq")
  [ -n "$max" ] || max=$(read_setting "$policy/scaling_max_freq")
  [ -n "$max" ] || fail "cannot determine maximum frequency for $policy"
  hardware_max=$max
  target_min=$max
  if [ -n "$requested_khz" ]; then
    available=$(read_setting "$policy/scaling_available_frequencies")
    supported=0
    for frequency in $available; do
      [ "$frequency" != "$requested_khz" ] || supported=1
    done
    [ "$supported" = 1 ] || fail "$policy does not advertise requested frequency $requested_khz kHz; available: ${available:-unknown}"
    hardware_min=$(read_setting "$policy/cpuinfo_min_freq")
    [ -n "$hardware_min" ] || fail "cannot determine minimum frequency for $policy"
    [ "$requested_khz" -ge "$hardware_min" ] && [ "$requested_khz" -le "$hardware_max" ] ||
      fail "requested frequency is outside hardware limits for $policy"
    max=$requested_khz
    target_min=$requested_khz
  fi
  if [ "$frequency_mode" = ondemand ]; then
    target_min=$(read_setting "$policy/cpuinfo_min_freq")
    [ -n "$target_min" ] || fail "cannot determine minimum frequency for $policy"
    case " $(read_setting "$policy/scaling_available_governors") " in
      *' ondemand '*) ;;
      *) fail "ondemand is not available for $policy" ;;
    esac
  fi
}

verify_policy()
{
  governor=$(read_setting "$policy/scaling_governor" unknown)
  minimum=$(read_setting "$policy/scaling_min_freq" unknown)
  maximum=$(read_setting "$policy/scaling_max_freq" unknown)
  if [ "$allow_unfixed" != 1 ] &&
     { [ "$governor" != "$target_governor" ] ||
       [ "$minimum" != "$target_min" ] || [ "$maximum" != "$max" ]; }; then
    fail "$policy configuration mismatch: governor=$governor min=$minimum max=$maximum expected=$target_governor:$target_min:$max"
  fi
}

is_worker_policy()
{
  related=$1
  for cpu in $related; do
    case "$cpu" in
      1|2|3) return 0 ;;
    esac
  done
  return 1
}

read_setting()
{
  path=$1
  fallback=${2:-}
  value=$(cat "$path" 2>/dev/null || true)
  if [ -n "$value" ]; then
    printf '%s\n' "$value"
  else
    printf '%s\n' "$fallback"
  fi
}

write_setting()
{
  path=$1
  value=$2
  if [ -w "$path" ]; then
    printf '%s\n' "$value" > "$path"
    return 0
  fi
  [ "$allow_unfixed" = 1 ] && return 0
  fail "$path is not writable"
}

apply_policy()
{
  policy=$1
  policy_targets

  # Widen first: a previous minimum may exceed the new fixed target.
  write_setting "$policy/scaling_max_freq" "$hardware_max"
  write_setting "$policy/scaling_min_freq" "$target_min"
  write_setting "$policy/scaling_max_freq" "$max"
  write_setting "$policy/scaling_governor" "$target_governor"
  verify_policy
  if [ "$verbose" = 1 ]; then
    echo "[AES-ENV] policy=$(basename "$policy") governor=$governor min_khz=$minimum max_khz=$maximum"
  fi
  return 0
}

restore_policy()
{
  policy=$1
  governor=$2
  minimum=$3
  maximum=$4
  cpu_min=$5

  # Drop the temporary high minimum before restoring the old maximum.
  write_setting "$policy/scaling_min_freq" "$cpu_min"
  write_setting "$policy/scaling_max_freq" "$maximum"
  write_setting "$policy/scaling_min_freq" "$minimum"
  write_setting "$policy/scaling_governor" "$governor"
}

case "$action" in
  apply|verify|restore) ;;
  *) fail "usage: $0 [apply|verify|restore]" ;;
esac

if [ "$action" = restore ]; then
  [ -r "$state_file" ] || fail "frequency state is missing: $state_file"
  restored=0
  while IFS='|' read -r policy governor minimum maximum cpu_min; do
    [ -n "$policy" ] || continue
    [ -d "$policy" ] ||
      fail "cpufreq policy disappeared before restore: $policy"
    restore_policy "$policy" "$governor" "$minimum" "$maximum" "$cpu_min"
    restored=$((restored + 1))
  done < "$state_file"
  rm -f "$state_file"
  echo "[AES-ENV] restored worker CPU frequency policies=$restored helper=v$helper_version"
  exit 0
fi

found=0
locked_frequency=
if [ "$action" = apply ]; then
  [ ! -e "$state_file" ] || fail "frequency state already exists: $state_file"
  : > "$state_file"
fi

for policy in "$cpufreq_root"/policy*; do
  [ -d "$policy" ] || continue
  related=$(read_setting "$policy/related_cpus")
  is_worker_policy "$related" || continue
  found=$((found + 1))

  policy_targets

  if [ "$action" = apply ]; then
    governor=$(read_setting "$policy/scaling_governor")
    minimum=$(read_setting "$policy/scaling_min_freq")
    maximum=$(read_setting "$policy/scaling_max_freq")
    cpu_min=$(read_setting "$policy/cpuinfo_min_freq" "$minimum")
    [ -n "$governor" ] && [ -n "$minimum" ] && [ -n "$maximum" ] &&
      [ -n "$cpu_min" ] || fail "cannot snapshot $policy"
    printf '%s|%s|%s|%s|%s\n' \
      "$policy" "$governor" "$minimum" "$maximum" "$cpu_min" \
      >> "$state_file"
    apply_policy "$policy"
  fi

  verify_policy
  if [ -n "$locked_frequency" ] && [ "$locked_frequency" != "$max" ] &&
     [ "$allow_unfixed" != 1 ] && [ "$frequency_mode" = fixed ]; then
    fail "worker CPU policies have different targets: $locked_frequency vs $max"
  fi
  locked_frequency=$max
  echo "[AES-ENV] policy=$(basename "$policy") cpus=$related governor=$governor min_khz=$minimum max_khz=$maximum"
done

if [ "$found" -eq 0 ]; then
  if [ "$action" = apply ]; then
    rm -f "$state_file"
  fi
  [ "$allow_unfixed" = 1 ] ||
    fail "no cpufreq policy covering worker CPU1-3"
  echo "[AES-ENV] warning: worker CPU frequency is not fixed" >&2
fi

if [ "$frequency_mode" = ondemand ]; then
  echo "[AES-ENV] dynamic CPU frequency policies=$found governor=ondemand helper=v$helper_version"
else
  echo "[AES-ENV] worker CPU frequency locked policies=$found target_khz=${locked_frequency:-unknown} helper=v$helper_version"
fi
