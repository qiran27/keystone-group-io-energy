#ifndef SQLITE_BLOCK_LATENCY_H
#define SQLITE_BLOCK_LATENCY_H
#include <stdint.h>
#define SQLITE_BLOCK_LATENCY_MARKER "keystone-sqlite-block-latency-v1"
#define SQLITE_BLOCK_LATENCY_FLAG UINT64_C(256)
#define SQLITE_BLOCK_LATENCY_MAGIC UINT64_C(0x53424c4154303031)
#define SQLITE_BLOCK_LATENCY_MAX 1024
/* One existing buffer batch, not one SQL transaction or an external request. */
struct sqlite_block_event {
  uint64_t generation, ring_slot, descriptors, bytes;
  uint64_t prepare_ticks, submit_ticks, complete_ticks;
};
struct sqlite_block_trace {
  uint64_t magic, version, count, dropped;
  struct sqlite_block_event events[SQLITE_BLOCK_LATENCY_MAX];
};
#endif
