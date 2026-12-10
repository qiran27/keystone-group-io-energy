#include "../signing/platform.h"
#include "../signing/protocol.h"
#include "../signing/reserve.h"
#include "../signing/diagnostics.h"

struct queued_sign { struct sign_request request; uint64_t accepted_tick; };
struct sign_slot {
  uint64_t batch, active, stopped, awaiting_receipt;
  struct sign_packet sent;
};
static struct queued_sign queue[SIGN_QUEUE];
static struct sign_slot slots[SIGN_MAX_WORKERS];
static struct sign_input incoming;
static struct sign_output outgoing;
struct prepared_sign { uint64_t active,epoch,stamp,home_collected; struct sign_reserve_payload value; };
static struct prepared_sign prepared[3][KEYSTONE_RESERVE_MAX];
static struct sign_pool_stats pool_stats;
static uint64_t schedule_enabled, immediate_offers, early_reaped, home_budget_deferrals;
static int sync_trace;
enum { RESERVE_FULL, RESERVE_OFFER_ONE, RESERVE_REAP_ONLY, RESERVE_OFFER_ALL };

static int schedule_command(uintptr_t op) {
  struct keystone_reserve_io io={0};
  struct keystone_request_sched_stats sm;
  struct sign_schedule_stats stats;
  io.op=op; io.seq=KEYSTONE_REQUEST_SCHED_VERSION; io.size=sizeof(sm);
  if (sign_reserve_call(&io) || !io.ok) return -1;
  memcpy(&sm,io.data,sizeof(sm));
  if (sm.version!=KEYSTONE_REQUEST_SCHED_VERSION || !sm.enabled) return -1;
  stats=(struct sign_schedule_stats){SIGN_SCHEDULE_MAGIC,sm.version,sm.enabled,
      sm.picks,sm.reserve_picks,sm.continuation_picks,sm.aged_picks,immediate_offers,
      early_reaped,home_budget_deferrals};
  return copy_to_shared_utm(SIGN_SCHEDULE_STATS_OFFSET,&stats,sizeof(stats));
}

static int service_reserves(uint64_t setting,uint64_t workers,uint64_t first,
    uint64_t *head,uint64_t tail,uint64_t *completed,int phase) {
  if (phase==RESERVE_FULL || phase==RESERVE_REAP_ONLY)
  for (uint64_t lane=0;lane<3;++lane) for (uint64_t j=0;j<sign_lane_reserves(setting,workers,lane);++j) {
    const uint64_t k=sign_lane_reserves(setting,workers,lane);
    struct prepared_sign *s=&prepared[lane][j];
    if (!s->active || outgoing.count>=SIGN_BATCH) continue;
    struct sign_packet *expected=&s->value.packet;
    struct keystone_reserve_io io={0};
    io.op=KEYSTONE_RESERVE_REAP; io.lane=lane; io.index=j; io.rank=expected->worker/3;
    io.count=k; io.size=sizeof(s->value); io.epoch=s->epoch; io.home_batch=expected->batch; io.seq=expected->request.id;
    uint64_t reap_begin=sign_diag_selected(io.seq) ? sign_diag_now() : 0;
    if (sign_reserve_call(&io)) return -1;
    if (!io.ok) continue;
    sign_diag_record(SD_RESERVE_REAP_BEGIN,io.seq,expected->batch,reap_begin);
    sign_diag_record(SD_RESERVE_REAP_RETURN,io.seq,expected->batch,0);
    struct sign_reserve_payload returned;
    memcpy(&returned,io.data,sizeof(returned));
    struct sign_packet *p=&returned.packet;
    if (memcmp(p,expected,offsetof(struct sign_packet,response)) ||
        p->response.id!=io.seq || p->response.worker!=expected->worker || p->response.key_version!=1 ||
        p->response.status || p->response.accepted_tick!=expected->response.accepted_tick ||
        p->response.dispatch_tick!=expected->response.dispatch_tick ||
        p->response.dispatch_exchange!=expected->response.dispatch_exchange ||
        p->response.previous_id!=expected->response.previous_id || !returned.home_finish ||
        p->response.start_tick<returned.home_finish || p->response.finish_tick<p->response.start_tick) return -1;
    p->response.complete_tick=group_pmp_rdtime();
    outgoing.responses[outgoing.count++]=p->response; ++*completed;
    ++pool_stats.results;
    if (phase==RESERVE_REAP_ONLY) ++early_reaped;
    if (s->stamp<returned.home_finish) ++pool_stats.overlap;
    if (returned.home_start<=s->stamp && s->stamp<returned.home_finish) ++pool_stats.during_home_sign;
    if (!s->home_collected || p->response.start_tick<s->home_collected) ++pool_stats.started_before_home_collected;
    s->active=0;
  }
  if (phase==RESERVE_REAP_ONLY) return 0;
  for (uint64_t i=0;i<(phase==RESERVE_OFFER_ONE ? 1 : workers) && *head<tail;++i) {
    uint64_t w=(first+i)%workers,lane=w%3;
    const uint64_t k=sign_lane_reserves(setting,workers,lane);
    if (!slots[w].active || slots[w].sent.operation!=SIGN_POOL_HOME_BASE+k) continue;
    uint64_t j;
    for (j=0;j<k;++j)
      if (prepared[lane][j].active && prepared[lane][j].value.packet.worker==w &&
          prepared[lane][j].value.packet.batch==slots[w].batch) break;
    if (j!=k) continue;
    for (j=0;j<k && prepared[lane][j].active;++j) {}
    if (j==k) continue;
    struct prepared_sign *s=&prepared[lane][j];
    memset(s,0,sizeof(*s));
    struct sign_packet *p=&s->value.packet;
    p->magic=SIGN_MAGIC; p->version=SIGN_VERSION; p->worker=w; p->batch=slots[w].batch; p->operation=SIGN_OP_SIGN;
    p->request=queue[*head%SIGN_QUEUE].request;
    p->response.id=p->request.id; p->response.worker=w; p->response.key_version=1;
    p->response.accepted_tick=queue[*head%SIGN_QUEUE].accepted_tick;
    p->response.dispatch_tick=group_pmp_rdtime();
    p->response.dispatch_exchange=outgoing.exchange;
    struct keystone_reserve_io io={0};
    io.op=KEYSTONE_RESERVE_OFFER; io.lane=lane; io.rank=w/3; io.index=j; io.count=k;
    io.size=sizeof(s->value); io.home_batch=p->batch; io.seq=p->request.id;
    memcpy(io.data,&s->value,sizeof(s->value));
    uint64_t offer_begin=sign_diag_selected(io.seq) ? sign_diag_now() : 0;
    if (sign_reserve_call(&io)) return -1;
    if (!io.ok) { ++pool_stats.late_offers; continue; }
    sign_diag_record(SD_RESERVE_OFFER_BEGIN,io.seq,p->batch,offer_begin);
    sign_diag_record(SD_RESERVE_PUBLISH,io.seq,p->batch,io.stamp);
    ++*head; ++pool_stats.offers; s->active=1; s->epoch=io.epoch; s->stamp=io.stamp;
    if (phase==RESERVE_OFFER_ONE) ++immediate_offers;
  }
  return 0;
}

static void sync_output_trace(uint64_t stage) {
  if (!sync_trace || !outgoing.count) return;
  uint64_t tick=group_pmp_rdtime();
  for (uint64_t i=0;i<outgoing.count;++i)
    sign_diag_record(stage,outgoing.responses[i].id,outgoing.exchange,tick);
}

static int exchange(void) {
  uint64_t payload = UINT64_C(0x4f43414c4c424c4b), ack = 0;
  sync_output_trace(SD_SYNC_OUTPUT_BEGIN);
  if (copy_to_shared_utm(SIGN_OUTPUT_OFFSET, &outgoing, sizeof(outgoing))) return -1;
  __sync_synchronize();
  sync_output_trace(SD_SYNC_OCALL_BEGIN);
  if (ocall(1, &payload, sizeof(payload), &ack, sizeof(ack)) ||
      ack != UINT64_C(0x47504d504f43414c)) return -1;
  return 0;
}

static int sign_master_run(void) {
  struct sign_config config;
  struct sign_schedule_config schedule;
  struct keystone_yxstm_layout_info layout;
  uint64_t head = 0, tail = 0, completed = 0, stopped = 0, cursor = 0;
  if (copy_from_shared(&config, SIGN_CONFIG_OFFSET, sizeof(config)) || !sign_config_valid(&config) ||
      group_pmp_yxstm_query_layout(&layout, sizeof(layout)) || layout.role != GROUP_ROLE_MASTER) return 1;
  memset(&outgoing, 0, sizeof(outgoing));
  if (config.reserves>SIGN_RESERVES_AUTO) return 1;
  if (copy_from_shared(&schedule,SIGN_SCHEDULE_CONFIG_OFFSET,sizeof(schedule))) return 1;
  if (schedule.magic!=SIGN_SCHEDULE_MAGIC || schedule.enabled!=1) return 1;
  schedule_enabled=schedule.enabled; immediate_offers=early_reaped=home_budget_deferrals=0;
  if (schedule_enabled && schedule_command(KEYSTONE_RESERVE_SCHED_ENABLE)) return 17;
  memset(&pool_stats,0,sizeof(pool_stats)); pool_stats.magic=SIGN_POOL_MAGIC; pool_stats.k=config.reserves;
  outgoing.magic = SIGN_MAGIC; outgoing.version = SIGN_VERSION; outgoing.credits = SIGN_BATCH;
  sync_trace=config.per_worker_sync && sd_config.every;
  if (sync_trace) {
    const uint64_t marker=SIGN_SYNC_TRACE_MAGIC;
    if (copy_to_shared_utm(SIGN_SYNC_TRACE_MARKER_OFFSET,&marker,sizeof(marker))) return 18;
  }
  for (;;) {
    uint64_t start;
    const uint64_t sweep_start = cursor;
    if (exchange()) return 2;
    if (outgoing.done) return sign_diag_finish() ? 18 : 0;
    /* Entire fixed-size mailbox is copied into EPM BEFORE interpreting fields.
     * No later validation/dispatch re-reads a Host-controlled pointer. */
    start = group_pmp_rdtime();
    if (copy_from_shared(&incoming, SIGN_INPUT_OFFSET, sizeof(incoming)) ||
        incoming.magic != SIGN_MAGIC || incoming.version != SIGN_VERSION ||
        incoming.exchange != outgoing.exchange || incoming.count > outgoing.credits ||
        incoming.count > SIGN_BATCH || incoming.count > config.requests - outgoing.accepted) return 3;
    /* A matching mailbox reply follows Host consumption of this output. This
     * releases only responses we actually published, not Host-selected slots. */
    if (config.per_worker_sync) {
      uint64_t acknowledged = outgoing.completed;
      if (outgoing.accepted < acknowledged ||
          outgoing.accepted - acknowledged > config.workers ||
          incoming.count > config.workers - (outgoing.accepted - acknowledged)) return 3;
      sync_output_trace(SD_SYNC_RECEIPT_ACK);
      for (uint64_t i=0; i<outgoing.count; ++i)
        slots[outgoing.responses[i].worker].awaiting_receipt=0;
    }
    for (uint64_t i = 0; i < incoming.count; ++i) {
      if (!sign_request_valid(&incoming.requests[i], outgoing.accepted + 1)) return 4;
      queue[tail % SIGN_QUEUE].request = incoming.requests[i];
      queue[tail % SIGN_QUEUE].accepted_tick = group_pmp_rdtime();
      ++tail; ++outgoing.accepted;
    }
    outgoing.validation_ticks += group_pmp_rdtime() - start;
    outgoing.count = 0;
    uint64_t remaining_homes = 0;
    if (schedule_enabled) {
      /* Free finished reserve slots before publishing the next home batch. */
      if (service_reserves(config.reserves,config.workers,sweep_start,&head,tail,&completed,
                           RESERVE_REAP_ONLY)) return 15;
      for (uint64_t w=0;w<config.workers;++w) if (!slots[w].stopped) ++remaining_homes;
    }
    for (uint64_t index = 0; index < config.workers; ++index) {
      const uint64_t worker = (sweep_start + index) % config.workers;
      struct sign_slot* slot = &slots[worker];
      struct keystone_yxstm_slot_info info;
      struct keystone_yxstm_slot_command cmd;
      struct sign_packet packet;
      uint64_t lane = worker % 3, rank = worker / 3;
      volatile uint8_t* shared;
      if (slot->stopped) continue;
      if (schedule_enabled) --remaining_homes;
      if (group_pmp_yxstm_query_slot_info(&info, lane, rank)) return 5;
      if (info.slot_size < sizeof(packet)) return 6;
      shared = group_pmp_mixed_slot_payload(&layout, lane, info.slot_offset);
      if (slot->active && info.state == YXSTM_SLOT_DONE && outgoing.count < SIGN_BATCH) {
        start = group_pmp_rdtime();
        sign_diag_record(SD_HOME_COLLECT_BEGIN,slot->sent.request.id,slot->batch,0);
        if (info.batch_id != slot->batch || info.task_id != worker + 1 ||
            info.sequence != slot->sent.request.id || info.payload_size != sizeof(packet)) return 7;
        memset(&cmd, 0, sizeof(cmd));
        cmd.operation = KEYSTONE_YXSTM_SLOT_MASTER_AGGREGATE_ACQUIRE;
        cmd.lane_id = lane; cmd.slot_id = rank; cmd.expected_epoch = info.epoch;
        cmd.batch_id = info.batch_id; cmd.task_id = info.task_id; cmd.sequence = info.sequence;
        cmd.payload_size = info.payload_size; cmd.digest = info.digest; cmd.permissions = KEYSTONE_YXSTM_PERM_R;
        if (group_pmp_yxstm_slot_command(&cmd) || cmd.state != YXSTM_SLOT_AGGREGATING) return 8;
        memcpy(&packet, (const void*)(uintptr_t)shared, sizeof(packet));
        if (packet.magic != SIGN_MAGIC || packet.version != SIGN_VERSION || packet.worker != worker ||
            packet.batch != slot->batch || packet.operation != slot->sent.operation ||
            memcmp(&packet.request, &slot->sent.request, sizeof(packet.request)) ||
            packet.response.id != slot->sent.response.id || packet.response.worker != worker ||
            packet.response.key_version != 1 || packet.response.status ||
            packet.response.accepted_tick != slot->sent.response.accepted_tick ||
            packet.response.dispatch_tick != slot->sent.response.dispatch_tick ||
            packet.response.dispatch_exchange != slot->sent.response.dispatch_exchange ||
            packet.response.previous_id != slot->sent.response.previous_id) return 9;
        cmd.operation = KEYSTONE_YXSTM_SLOT_MASTER_AGGREGATE_COMPLETE;
        if (group_pmp_yxstm_slot_command(&cmd) || cmd.state != YXSTM_SLOT_FREE) return 10;
        sign_diag_record(SD_HOME_COLLECT_RETURN,packet.request.id,packet.batch,0);
        slot->active = 0;
        if (packet.operation == SIGN_OP_STOP) { slot->stopped = 1; ++stopped; }
        else {
          packet.response.complete_tick = group_pmp_rdtime();
          for (uint64_t j=0;j<sign_lane_reserves(config.reserves,config.workers,lane);++j) {
            struct prepared_sign *s=&prepared[lane][j];
            if (s->active && s->value.packet.worker==worker && s->value.packet.batch==packet.batch)
              s->home_collected=packet.response.complete_tick;
          }
          outgoing.responses[outgoing.count++] = packet.response;
          slot->awaiting_receipt = config.per_worker_sync;
          ++completed;
        }
        outgoing.aggregate_ticks += group_pmp_rdtime() - start;
        if (group_pmp_yxstm_query_slot_info(&info, lane, rank)) return 11;
      }
      if (!slot->active && !slot->stopped && !slot->awaiting_receipt &&
          (head < tail || completed == config.requests)) {
        start = group_pmp_rdtime();
        if (info.state != YXSTM_SLOT_FREE) return 12;
        memset(&packet, 0, sizeof(packet));
        packet.magic = SIGN_MAGIC; packet.version = SIGN_VERSION;
        packet.worker = worker; packet.batch = ++slot->batch;
        packet.operation = head < tail ? SIGN_OP_SIGN : SIGN_OP_STOP;
        if (packet.operation == SIGN_OP_SIGN) {
          if (config.reserves) packet.operation=SIGN_POOL_HOME_BASE+sign_lane_reserves(config.reserves,config.workers,lane);
          packet.request = queue[head % SIGN_QUEUE].request;
          packet.response.accepted_tick = queue[head % SIGN_QUEUE].accepted_tick;
          ++head;
        } else packet.request.id = config.requests + worker + 1;
        packet.response.id = packet.request.id; packet.response.worker = worker;
        packet.response.key_version = 1; packet.response.dispatch_tick = group_pmp_rdtime();
        packet.response.dispatch_exchange = outgoing.exchange;
        if (config.per_worker_sync) packet.response.previous_id = slot->sent.request.id;
        sign_diag_record(SD_HOME_DISPATCH_BEGIN,packet.request.id,packet.batch,packet.response.dispatch_tick);
        memset(&cmd, 0, sizeof(cmd));
        cmd.operation = KEYSTONE_YXSTM_SLOT_MASTER_DISPATCH_ACQUIRE;
        cmd.lane_id = lane; cmd.slot_id = rank; cmd.expected_epoch = info.epoch;
        cmd.batch_id = packet.batch; cmd.task_id = worker + 1; cmd.sequence = packet.request.id;
        cmd.payload_size = sizeof(packet); cmd.permissions = KEYSTONE_YXSTM_PERM_R | KEYSTONE_YXSTM_PERM_W;
        if (group_pmp_yxstm_slot_command(&cmd) || cmd.state != YXSTM_SLOT_DISPATCHING) return 13;
        memcpy((void*)(uintptr_t)shared, &packet, sizeof(packet));
        __sync_synchronize();
        cmd.operation = KEYSTONE_YXSTM_SLOT_MASTER_DISPATCH_PUBLISH;
        if (group_pmp_yxstm_slot_command(&cmd) || cmd.state != YXSTM_SLOT_READY) return 14;
        sign_diag_record(SD_HOME_PUBLISH_RETURN,packet.request.id,packet.batch,0);
        slot->sent = packet; slot->active = 1;
        cursor = (worker + 1) % config.workers;
        outgoing.dispatch_ticks += group_pmp_rdtime() - start;
      }
      /* Protect one request for each not-yet-visited home. Already visited
       * homes no longer inflate this budget. SM still rejects late offers. */
      if (schedule_enabled && slot->active && info.state!=YXSTM_SLOT_DONE && head<tail) {
        if (tail-head>remaining_homes) {
          if (service_reserves(config.reserves,config.workers,worker,&head,tail,&completed,
                               RESERVE_OFFER_ONE)) return 15;
        } else ++home_budget_deferrals;
      }
    }
    if (config.reserves && service_reserves(config.reserves,config.workers,sweep_start,&head,tail,&completed,
        schedule_enabled ? RESERVE_OFFER_ALL : RESERVE_FULL)) return 15;
    outgoing.pending = outgoing.accepted - completed;
    outgoing.completed = completed;
    outgoing.credits = SIGN_QUEUE - (tail - head);
    if (outgoing.credits > SIGN_BATCH) outgoing.credits = SIGN_BATCH;
    outgoing.done = stopped == config.workers;
    if (outgoing.done && schedule_enabled && schedule_command(KEYSTONE_RESERVE_SCHED_QUERY)) return 17;
    if (outgoing.done && config.reserves &&
        (pool_stats.offers!=pool_stats.results ||
         copy_to_shared_utm(SIGN_POOL_STATS_OFFSET,&pool_stats,sizeof(pool_stats)))) return 16;
    ++outgoing.exchange;
  }
}

int main(void) {
  return sign_diag_run(sign_master_run);
}
