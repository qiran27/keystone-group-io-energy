#ifndef KEYSTONE_SIGN_ADMISSION_H
#define KEYSTONE_SIGN_ADMISSION_H
#include <stdint.h>
#include <string.h>

enum sign_execution_mode { SIGN_MODE_ASYNC, SIGN_MODE_SYNC, SIGN_MODE_SYNC_WAVE };
#define SIGN_SYNC_REVISION "sign-sync-per-worker-v1-20261208"
#define SIGN_SYNC_DVFS_REVISION "sign-sync-dvfs-model-v1-20261209"

/* Optional continuous 15s/10s/15s study, 18000 requests in bursts of ten. */
static inline uint64_t sign_200_1200_200_ns(uint64_t id) {
  const uint64_t batch=(id-1)/10;
  if(batch<300) return batch*UINT64_C(50000000);
  if(batch<1500) return UINT64_C(15000000000)+(batch-300)*UINT64_C(10000000000)/1200;
  return UINT64_C(25000000000)+(batch-1500)*UINT64_C(50000000);
}

static inline const char* sign_mode_name(enum sign_execution_mode mode) {
  return mode == SIGN_MODE_SYNC ? "sync" : mode == SIGN_MODE_SYNC_WAVE ? "sync-wave" : "async";
}
static inline const char* sign_submission_policy(enum sign_execution_mode mode) {
  return mode == SIGN_MODE_SYNC ? "per-worker-blocking" :
      mode == SIGN_MODE_SYNC_WAVE ? "blocking-worker-wave" : "credit-pipeline";
}

static inline int sign_receipt_ack_pending(enum sign_execution_mode mode, uint64_t results) {
  return mode == SIGN_MODE_SYNC && results != 0;
}

/* Three 20-second phases; each batch contains ten requests. IDs start at one. */
static inline uint64_t sign_low_high_low_ns(uint64_t id) {
  uint64_t batch = (id - 1) / 10;
  if (batch < 400) return batch * UINT64_C(50000000);
  if (batch < 1200) return UINT64_C(20000000000) + (batch - 400) * UINT64_C(25000000);
  return UINT64_C(40000000000) + (batch - 1200) * UINT64_C(50000000);
}

/* Anchor each phase to the service clock; do not accumulate rounded us. */
static inline uint64_t sign_750_1000_750_ns(uint64_t id) {
  uint64_t batch = (id - 1) / 10;
  if (batch < 1500) return batch * UINT64_C(10000000000) / 750;
  if (batch < 3500) return UINT64_C(20000000000) + (batch - 1500) * UINT64_C(10000000);
  return UINT64_C(40000000000) + (batch - 3500) * UINT64_C(10000000000) / 750;
}

static inline int sign_parse_mode(const char* name, enum sign_execution_mode* mode) {
  if (!strcmp(name, "async")) *mode = SIGN_MODE_ASYNC;
  else if (!strcmp(name, "sync")) *mode = SIGN_MODE_SYNC;
  else if (!strcmp(name, "sync-wave")) *mode = SIGN_MODE_SYNC_WAVE;
  else return 0;
  return 1;
}

/* Each independent synchronous Worker has one outstanding call. Master also
 * gates home reuse on Host receipt. Keep legacy waves and Async unchanged. */
static inline uint64_t sign_admission_budget(enum sign_execution_mode mode,
    uint64_t workers, uint64_t credits, uint64_t sent, uint64_t received) {
  if (received > sent) return 0;
  if (mode == SIGN_MODE_SYNC) {
    const uint64_t inflight = sent - received;
    if (inflight >= workers) return 0;
    if (credits > workers - inflight) credits = workers - inflight;
  } else if (mode == SIGN_MODE_SYNC_WAVE) {
    if (sent != received) return 0;
    if (credits > workers) credits = workers;
  }
  return credits;
}
#endif
