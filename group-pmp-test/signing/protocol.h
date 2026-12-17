#ifndef KEYSTONE_TRANSIT_BENCH_PROTOCOL_H
#define KEYSTONE_TRANSIT_BENCH_PROTOCOL_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#define SIGN_MAGIC UINT64_C(0x5349474e53525631)
#define SIGN_VERSION 3
#define SIGN_MAX_WORKERS 9
#define SIGN_BATCH 9
#define SIGN_QUEUE 64
#define SIGN_INPUT_MAX 1024
#define SIGN_MAX_REQUESTS 100000
#define SIGN_CONFIG_OFFSET 4096
#define SIGN_SCHEDULE_CONFIG_OFFSET 4224
#define SIGN_SCHEDULE_STATS_OFFSET 4352
#define SIGN_SCHEDULE_MAGIC UINT64_C(0x5349474e53434832)
struct sign_schedule_config { uint64_t magic, enabled; };
struct sign_schedule_stats {
  uint64_t magic, version, enabled, picks, reserve_picks, continuation_picks, aged_picks;
  uint64_t immediate_offers, early_reaped, home_budget_deferrals;
};
#define SIGN_INPUT_OFFSET 8192
#define SIGN_OUTPUT_OFFSET 24576
#define SIGN_WORKER_READY_OFFSET 65536
#define SIGN_UTM_BYTES 131072
#define SIGN_KEY_NAME "bench-sign"
#define WEB_REQUEST_REVISION "web-short-requests-v1-20261212"
#define SIGN_OP_SIGN 1
#define SIGN_OP_STOP 2

/* Fixed-width local ABI, not Vault's HTTP/JSON wire format. */
#define SIGN_POOL_STATS_OFFSET 5120
#define SIGN_POOL_MAGIC UINT64_C(0x5350474e504f4f4c)
#define SIGN_POOL_HOME_BASE 16
#define SIGN_RESERVES_AUTO 4
static inline uint64_t sign_lane_reserves(uint64_t setting, uint64_t workers, uint64_t lane) {
  return setting == SIGN_RESERVES_AUTO ? (workers + 2 - lane) / 3 : setting;
}
struct sign_config { uint64_t magic, version, workers, requests, reserves, per_worker_sync; };
struct sign_pool_stats {
  uint64_t magic, k, offers, results, overlap, late_offers;
  uint64_t during_home_sign, started_before_home_collected;
};
struct sign_request {
  uint64_t id, key_version, input_size;
  char key_name[32];
  uint8_t input[SIGN_INPUT_MAX];
};
static inline int sign_request_kind(const struct sign_request* r) {
  static const char keys[3][32]={SIGN_KEY_NAME,"bench-hmac","bench-json"};
  unsigned i;
  for(i=0;i<3;++i) if(!memcmp(r->key_name,keys[i],32)) return (int)i;
  return -1;
}
struct sign_input {
  uint64_t magic, version, exchange, count;
  struct sign_request requests[SIGN_BATCH];
};
struct sign_response {
  uint64_t id, worker, key_version, status;
  uint64_t accepted_tick, dispatch_tick, start_tick, finish_tick, complete_tick;
  uint64_t dispatch_exchange, previous_id;
  uint8_t public_key[64], signature[64];
};
struct sign_output {
  uint64_t magic, version, exchange, credits, count, pending, done;
  uint64_t accepted, completed, validation_ticks, dispatch_ticks, aggregate_ticks;
  struct sign_response responses[SIGN_BATCH];
};
struct sign_packet {
  uint64_t magic, version, operation, worker, batch;
  struct sign_request request;
  struct sign_response response;
};
typedef char sign_input_must_fit[(SIGN_INPUT_OFFSET + sizeof(struct sign_input) <= SIGN_OUTPUT_OFFSET) ? 1 : -1];
struct sign_reserve_payload { struct sign_packet packet; uint64_t home_start,home_finish; };
typedef char sign_output_must_fit[(SIGN_OUTPUT_OFFSET + sizeof(struct sign_output) <= SIGN_WORKER_READY_OFFSET) ? 1 : -1];

static inline int sign_config_valid(const struct sign_config* c) {
  return c->magic == SIGN_MAGIC && c->version == SIGN_VERSION &&
      c->workers >= 1 && c->workers <= SIGN_MAX_WORKERS &&
      c->requests >= 1 && c->requests <= SIGN_MAX_REQUESTS &&
      c->per_worker_sync <= 1 && (!c->per_worker_sync || !c->reserves);
}
/* A public BENCHMARK admission policy, not client authentication. No Host
 * identity or scheduling hint grants authority over a production key. */
static inline int sign_request_valid(const struct sign_request* r, uint64_t expected) {
  const int kind=sign_request_kind(r);
  return r->id == expected && r->id && r->id <= SIGN_MAX_REQUESTS &&
      r->key_version == 1 && r->input_size <= SIGN_INPUT_MAX &&
      kind >= 0 && (kind!=1 || r->input_size==288) && (kind!=2 || r->input_size==0);
}
static inline void sign_make_request(struct sign_request* r, uint64_t id, size_t bytes) {
  size_t i;
  memset(r, 0, sizeof(*r));
  r->id = id; r->key_version = 1; r->input_size = bytes;
  memcpy(r->key_name, SIGN_KEY_NAME, sizeof(SIGN_KEY_NAME));
  for (i = 0; i < bytes && i < SIGN_INPUT_MAX; ++i)
    r->input[i] = (uint8_t)((id >> ((i % 8) * 8)) ^ (i * 37));
}
static inline uint64_t sign_arrival_ns(uint64_t id, uint64_t interval_us, uint64_t burst) {
  return ((id - 1) / burst) * interval_us * UINT64_C(1000);
}
#endif
