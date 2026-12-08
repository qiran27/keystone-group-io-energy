/* SPDX-License-Identifier: Dual BSD/GPL */
#ifndef KEYSTONE_LEASE_LOAD_H
#define KEYSTONE_LEASE_LOAD_H

struct keystone_lease_sample {
  unsigned long long lease_ns, wait_ns, entries;
  bool active;
};

/* New leases and reset counters need a baseline, not a synthetic load. */
static inline unsigned int keystone_lease_busy(
    const struct keystone_lease_sample *old,
    const struct keystone_lease_sample *now)
{
  unsigned long long elapsed, wait;

  if (!old->active || !now->active || old->entries != now->entries ||
      now->lease_ns <= old->lease_ns || now->wait_ns < old->wait_ns)
    return 0;
  elapsed = now->lease_ns - old->lease_ns;
  wait = now->wait_ns - old->wait_ns;
  if (wait >= elapsed)
    return 0;
  elapsed /= 1000;
  wait /= 1000;
  return elapsed ? (unsigned int)((elapsed - wait) * 100 / elapsed) : 0;
}

static inline unsigned int keystone_lease_target(unsigned int busy,
    unsigned int min_khz, unsigned int max_khz, unsigned int threshold)
{
  if (!busy || max_khz < min_khz)
    return 0;
  if (busy >= threshold)
    return max_khz;
  return min_khz + (unsigned long long)(max_khz - min_khz) * busy / 100;
}

static inline unsigned int keystone_lease_filter(unsigned int floor_khz,
    unsigned int target, unsigned int *lower_samples, unsigned int down_samples)
{
  if (target >= floor_khz) {
    *lower_samples = 0;
    return target;
  }
  if (++*lower_samples >= down_samples) {
    *lower_samples = 0;
    return target;
  }
  return floor_khz;
}
#endif
