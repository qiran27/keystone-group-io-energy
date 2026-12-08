/* SPDX-License-Identifier: Dual BSD/GPL */
#ifndef KEYSTONE_LEASE_IDLE_H
#define KEYSTONE_LEASE_IDLE_H
#include <linux/types.h>

enum lease_idle_state {
  LEASE_OFF, LEASE_CONTROL, LEASE_RUN_SM, LEASE_HOST_ACK,
  LEASE_IO_SERVICE, LEASE_NO_RUNNABLE, LEASE_EXIT, LEASE_STATE_COUNT
};
enum lease_wake_source {
  LEASE_WAKE_KICK = 1, LEASE_WAKE_MAILBOX = 2, LEASE_WAKE_LIFECYCLE = 4,
  LEASE_WAKE_INTERRUPT = 8, LEASE_WAKE_STOP = 16, LEASE_WAKE_UNKNOWN = 32,
  LEASE_WAKE_OCALL_COMMIT = 64, LEASE_WAKE_DISPATCH_COMMIT = 128
};
enum lease_run_outcome {
  LEASE_RUN_UNKNOWN, LEASE_RUN_NO_ENTRY, LEASE_RUN_ENTERED
};
bool keystone_idle_enabled(void);
int keystone_idle_init(void);
void keystone_idle_exit(void);
void keystone_idle_state(enum lease_idle_state state);
void keystone_idle_wait_begin(enum lease_idle_state state);
void keystone_idle_wait_end(unsigned int sources);
void keystone_idle_run_end(enum lease_run_outcome outcome);
void keystone_idle_signal(unsigned int cpu, unsigned int source);
unsigned int keystone_idle_take_signals(void);
#endif
