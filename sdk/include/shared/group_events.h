#ifndef KEYSTONE_GROUP_EVENTS_H
#define KEYSTONE_GROUP_EVENTS_H

#include "sm_call.h"

/* Driver-only extension: existing SM and single-event ABI remain unchanged. */
#define KEYSTONE_GROUP_EVENT_BATCH_MAX 8
struct keystone_group_event_record {
  uintptr_t group_generation;
  uintptr_t hart_id;
  uintptr_t eid;
  uintptr_t event;
  uintptr_t error;
  uintptr_t value;
  uintptr_t event_sequence;
  uintptr_t scheduler_epoch;
  uintptr_t queue_overflows;
};

struct keystone_ioctl_group_wait_events {
  struct keystone_abi_header abi;
  uintptr_t group_id;
  uintptr_t group_generation;
  uintptr_t event_mask;
  uintptr_t timeout_ms;
  /* Capacity zero probes support without consuming or waiting for events. */
  uintptr_t capacity;
  uintptr_t count;
  struct keystone_group_event_record events[KEYSTONE_GROUP_EVENT_BATCH_MAX];
};

KEYSTONE_ABI_STATIC_ASSERT(group_event_batch_fits_ioctl,
    sizeof(struct keystone_ioctl_group_wait_events) <= 1024);
#endif
