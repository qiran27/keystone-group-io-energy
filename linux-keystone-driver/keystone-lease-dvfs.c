// SPDX-License-Identifier: Dual BSD/GPL
#include <linux/cpu.h>
#include <linux/module.h>
#include "keystone-lease-dvfs.h"

#if IS_ENABLED(CONFIG_CPU_FREQ) && IS_ENABLED(CONFIG_RISCV_HSM_CPU_LEASE)
static bool lease_cpufreq;
module_param(lease_cpufreq, bool, 0444);
MODULE_PARM_DESC(lease_cpufreq,
    "Enable ondemand HSM-lease load floor; select at module load (default off)");
static unsigned int lease_cpufreq_sample_ms = 20;
module_param(lease_cpufreq_sample_ms, uint, 0444);
MODULE_PARM_DESC(lease_cpufreq_sample_ms, "Lease load sample interval, 10..1000 ms");
static unsigned int lease_cpufreq_up_threshold = 80;
module_param(lease_cpufreq_up_threshold, uint, 0444);
MODULE_PARM_DESC(lease_cpufreq_up_threshold,
    "Lease busy percentage requesting policy maximum, 1..100");
static unsigned int lease_cpufreq_down_samples = 5;
module_param(lease_cpufreq_down_samples, uint, 0444);
MODULE_PARM_DESC(lease_cpufreq_down_samples,
    "Consecutive lower targets before reducing floor, 1..100");
static const char keystone_lease_cpufreq_marker[] __used =
    "keystone-ondemand-lease-load-v1";

bool keystone_lease_dvfs_enabled(void) { return lease_cpufreq; }

/* Select the nearest supported OPP without exceeding the current policy cap. */
static unsigned int lease_nearest_opp(struct cpufreq_policy *policy,
                                     unsigned int target)
{
  struct cpufreq_frequency_table *entry;
  unsigned int best = 0, distance = UINT_MAX;

  if (!target || !policy->freq_table)
    return target;
  cpufreq_for_each_valid_entry(entry, policy->freq_table) {
    unsigned int freq = entry->frequency;
    unsigned int delta;

    if (freq > policy->max || freq < policy->cpuinfo.min_freq)
      continue;
    delta = freq > target ? freq - target : target - freq;
    if (delta < distance || (delta == distance && freq > best)) {
      best = freq;
      distance = delta;
    }
  }
  return best;
}

static void lease_set_floor(struct keystone_lease_dvfs *state,
                            unsigned int floor)
{
  int error;

  if (floor == state->floor_khz)
    return;
  error = freq_qos_update_request(&state->request, floor);
  state->last_error = error < 0 ? error : 0;
  if (error < 0) {
    pr_warn_ratelimited("keystone: lease CPUFreq request failed: %d\n", error);
    return;
  }
  state->floor_khz = floor;
  state->changes++;
}

static void lease_dvfs_work(struct work_struct *work)
{
  struct keystone_lease_dvfs *state = container_of(to_delayed_work(work),
      struct keystone_lease_dvfs, work);
  unsigned int i, target = 0, cap;

  mutex_lock(&state->lock);
  if (!state->running)
    goto out;
  state->busy = 0;
  state->active = 0;
  for (i = 0; i < state->count; i++) {
    struct keystone_lease_sample now;

    state->read_sample(state->cpus[i], &now);
    state->active += now.active;
    state->busy = max(state->busy,
        keystone_lease_busy(&state->previous[i], &now));
    state->previous[i] = now;
  }
  state->samples++;
  down_read(&state->policy->rwsem);
  state->ondemand = state->policy->governor &&
      !strcmp(state->policy->governor->name, "ondemand");
  cap = state->policy->max;
  if (state->ondemand && state->active)
    target = lease_nearest_opp(state->policy,
        keystone_lease_target(state->busy, state->policy->cpuinfo.min_freq,
            min(cap, state->policy->cpuinfo.max_freq),
            lease_cpufreq_up_threshold));
  up_read(&state->policy->rwsem);

  /* QoS notifiers must run without the policy rwsem. Caps bypass hysteresis. */
  if (!state->ondemand || !state->active) {
    state->lower_samples = 0;
    lease_set_floor(state, 0);
  } else {
    target = keystone_lease_filter(state->floor_khz, target,
        &state->lower_samples, lease_cpufreq_down_samples);
    lease_set_floor(state, min(target, cap));
  }
  queue_delayed_work_on(state->housekeeping, system_wq, &state->work,
      msecs_to_jiffies(lease_cpufreq_sample_ms));
out:
  mutex_unlock(&state->lock);
}

void keystone_lease_dvfs_init(struct keystone_lease_dvfs *state,
    void (*read_sample)(unsigned int, struct keystone_lease_sample *))
{
  mutex_init(&state->lock);
  INIT_DELAYED_WORK(&state->work, lease_dvfs_work);
  state->read_sample = read_sample;
}

/* Caller serializes prepare/start/stop with its group lifecycle mutex. */
int keystone_lease_dvfs_prepare(struct keystone_lease_dvfs *state,
    unsigned int housekeeping, const unsigned int *cpus, unsigned int count)
{
  struct cpufreq_policy *policy;
  unsigned int i;
  int error = 0;

  if (!lease_cpufreq)
    return 0;
  if (lease_cpufreq_sample_ms < 10 || lease_cpufreq_sample_ms > 1000 ||
      !lease_cpufreq_up_threshold || lease_cpufreq_up_threshold > 100 ||
      !lease_cpufreq_down_samples || lease_cpufreq_down_samples > 100 ||
      !count || count > KEYSTONE_LEASE_DVFS_CPUS)
    return -EINVAL;
  mutex_lock(&state->lock);
  if (state->policy) {
    error = -EBUSY;
    goto out;
  }
  policy = cpufreq_cpu_get(housekeeping);
  if (!policy) {
    error = -ENODEV;
    goto out;
  }
  down_read(&policy->rwsem);
  for (i = 0; i < count; i++) {
    if (!cpumask_test_cpu(cpus[i], policy->related_cpus)) {
      error = -EOPNOTSUPP;
      break;
    }
  }
  up_read(&policy->rwsem);
  if (error)
    goto put_policy;
  error = freq_qos_add_request(&policy->constraints, &state->request,
                               FREQ_QOS_MIN, 0);
  if (error < 0)
    goto put_policy;
  state->policy = policy;
  state->housekeeping = housekeeping;
  state->count = count;
  state->floor_khz = 0;
  state->lower_samples = 0;
  state->busy = state->active = 0;
  state->samples = state->changes = 0;
  state->last_error = 0;
  for (i = 0; i < count; i++) {
    state->cpus[i] = cpus[i];
    state->read_sample(cpus[i], &state->previous[i]);
  }
  error = 0;
  goto out;
put_policy:
  cpufreq_cpu_put(policy);
out:
  if (error) {
    state->last_error = error;
    pr_warn("keystone: lease CPUFreq prepare failed: %d\n", error);
  }
  mutex_unlock(&state->lock);
  return error;
}

void keystone_lease_dvfs_start(struct keystone_lease_dvfs *state)
{
  mutex_lock(&state->lock);
  if (state->policy) {
    state->running = true;
    queue_delayed_work_on(state->housekeeping, system_wq, &state->work,
        msecs_to_jiffies(lease_cpufreq_sample_ms));
  }
  mutex_unlock(&state->lock);
}

void keystone_lease_dvfs_stop(struct keystone_lease_dvfs *state)
{
  mutex_lock(&state->lock);
  state->running = false;
  mutex_unlock(&state->lock);
  /* Work never takes the group lifecycle mutex held by the caller. */
  cancel_delayed_work_sync(&state->work);
  mutex_lock(&state->lock);
  if (state->policy) {
    freq_qos_remove_request(&state->request);
    cpufreq_cpu_put(state->policy);
    state->policy = NULL;
    state->floor_khz = 0;
    state->active = 0;
    state->ondemand = false;
  }
  mutex_unlock(&state->lock);
}

int keystone_lease_dvfs_status(struct keystone_lease_dvfs *state,
    char *buffer, size_t size, unsigned int group)
{
  int length;

  mutex_lock(&state->lock);
  length = scnprintf(buffer, size, "1,%u,%u,%u,%u,%u,%u,%u,%u,%llu,%llu,%d\n",
      group, lease_cpufreq, state->running, state->housekeeping,
      state->ondemand, state->active, state->busy, state->floor_khz,
      state->samples, state->changes, state->last_error);
  mutex_unlock(&state->lock);
  return length;
}
#else
bool keystone_lease_dvfs_enabled(void) { return false; }
void keystone_lease_dvfs_init(struct keystone_lease_dvfs *state,
    void (*read_sample)(unsigned int, struct keystone_lease_sample *)) { }
int keystone_lease_dvfs_prepare(struct keystone_lease_dvfs *state,
    unsigned int housekeeping, const unsigned int *cpus, unsigned int count)
{ return 0; }
void keystone_lease_dvfs_start(struct keystone_lease_dvfs *state) { }
void keystone_lease_dvfs_stop(struct keystone_lease_dvfs *state) { }
int keystone_lease_dvfs_status(struct keystone_lease_dvfs *state,
    char *buffer, size_t size, unsigned int group)
{ return scnprintf(buffer, size, "1,%u,0,0,0,0,0,0,0,0,0,0\n", group); }
#endif
