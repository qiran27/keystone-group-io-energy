#ifndef KEYSTONE_SIGN_ADMISSION_H
#define KEYSTONE_SIGN_ADMISSION_H
#include <stdint.h>
#include <string.h>

enum sign_execution_mode { SIGN_MODE_ASYNC, SIGN_MODE_SYNC };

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
  else return 0;
  return 1;
}

/* Sync is a parallel, blocking wave, not a single globally serial Worker.
 * Keep original async credit admission unchanged. Arrival times never shift. */
static inline uint64_t sign_admission_budget(enum sign_execution_mode mode,
    uint64_t workers, uint64_t credits, uint64_t sent, uint64_t received) {
  if (received > sent) return 0;
  if (mode == SIGN_MODE_SYNC) {
    if (sent != received) return 0;
    if (credits > workers) credits = workers;
  }
  return credits;
}
#endif
