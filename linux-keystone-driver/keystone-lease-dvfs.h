/* SPDX-License-Identifier: Dual BSD/GPL */
#ifndef KEYSTONE_LEASE_DVFS_H
#define KEYSTONE_LEASE_DVFS_H

#include <linux/cpufreq.h>
#include <linux/mutex.h>
#include <linux/workqueue.h>
#include "keystone-lease-load.h"

#define KEYSTONE_LEASE_DVFS_CPUS 3
struct keystone_lease_dvfs {
  struct mutex lock;
  struct delayed_work work;
  struct cpufreq_policy *policy;
  struct freq_qos_request request;
  void (*read_sample)(unsigned int, struct keystone_lease_sample *);
  unsigned int cpus[KEYSTONE_LEASE_DVFS_CPUS];
  struct keystone_lease_sample previous[KEYSTONE_LEASE_DVFS_CPUS];
  unsigned int housekeeping, count, busy, active, floor_khz, lower_samples;
  unsigned long long samples, changes;
  int last_error;
  bool running, ondemand;
};

bool keystone_lease_dvfs_enabled(void);
void keystone_lease_dvfs_init(struct keystone_lease_dvfs *state,
    void (*read_sample)(unsigned int, struct keystone_lease_sample *));
int keystone_lease_dvfs_prepare(struct keystone_lease_dvfs *state,
    unsigned int housekeeping, const unsigned int *cpus, unsigned int count);
void keystone_lease_dvfs_start(struct keystone_lease_dvfs *state);
void keystone_lease_dvfs_stop(struct keystone_lease_dvfs *state);
int keystone_lease_dvfs_status(struct keystone_lease_dvfs *state,
    char *buffer, size_t size, unsigned int group);
#endif
