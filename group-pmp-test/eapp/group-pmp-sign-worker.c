#include "../signing/platform.h"
#include "../signing/protocol.h"
#include "../signing/crypto.h"
#include "../signing/reserve.h"
#include "../signing/diagnostics.h"

static int run_prepared(const struct keystone_yxstm_layout_info *layout,
    uint64_t batch, uint64_t count, uint64_t home_start, uint64_t home_finish,
    uint64_t home_id,uint64_t done_begin,uint64_t done_return,const uint8_t *priv, const uint8_t *pub) {
  struct keystone_reserve_io io={0};
  struct sign_reserve_payload value;
  io.op=KEYSTONE_RESERVE_TAKE; io.lane=layout->lane_id; io.rank=layout->slot_id;
  io.home_batch=batch; io.count=count; io.size=sizeof(value);
  uint64_t take_begin=sign_diag_now();
  if (sign_reserve_call(&io)) return -1;
  uint64_t take_return=sign_diag_now();
  if (!io.ok) {
    sign_diag_record(SD_TAKE_MISS_BEGIN,home_id,batch,take_begin);
    sign_diag_record(SD_TAKE_MISS_RETURN,home_id,batch,take_return);
    return 0;
  }
  memcpy(&value,io.data,sizeof(value));
  struct sign_packet *p=&value.packet;
  if (p->magic!=SIGN_MAGIC || p->version!=SIGN_VERSION || p->operation!=SIGN_OP_SIGN ||
      p->worker!=io.rank*3+io.lane || p->batch!=batch || !sign_request_valid(&p->request,io.seq) ||
      p->response.id!=io.seq || p->response.worker!=p->worker) return -1;
  value.home_start=home_start; value.home_finish=home_finish;
  sign_diag_record(SD_PRECEDING_HOME_FINISH,p->request.id,batch,home_finish);
  sign_diag_record(SD_PRECEDING_DONE_BEGIN,p->request.id,batch,done_begin);
  sign_diag_record(SD_PRECEDING_DONE_RETURN,p->request.id,batch,done_return);
  sign_diag_record(SD_RESERVE_TAKE_BEGIN,p->request.id,batch,take_begin);
  sign_diag_record(SD_RESERVE_TAKE_RETURN,p->request.id,batch,take_return);
  p->response.start_tick=group_pmp_rdtime();
  if (!sign_message(priv,p->request.input,p->request.input_size,p->response.signature)) return -1;
  p->response.finish_tick=group_pmp_rdtime();
  sign_diag_record(SD_SIGN_BEGIN,p->request.id,batch,p->response.start_tick);
  sign_diag_record(SD_SIGN_END,p->request.id,batch,p->response.finish_tick);
  memcpy(p->response.public_key,pub,sizeof(p->response.public_key));
  memcpy(io.data,&value,sizeof(value)); io.op=KEYSTONE_RESERVE_FINISH;
  sign_diag_record(SD_RESERVE_FINISH_BEGIN,p->request.id,batch,0);
  if (sign_reserve_call(&io) || !io.ok) return -1;
  sign_diag_record(SD_RESERVE_FINISH_RETURN,p->request.id,batch,0);
  return 0;
}

static int sign_worker_run(void) {
  struct keystone_yxstm_layout_info layout;
  struct keystone_yxstm_slot_info info;
  struct sealing_key seal;
  uint8_t priv[32] = {0}, pub[64] = {0};
  char domain[] = "keystone-transit-bench/bench-sign/version-1";
  uint64_t batch = 0, ready = SIGN_MAGIC;
  int rc = 1;
  if (group_pmp_yxstm_query_layout(&layout, sizeof(layout)) || layout.role != GROUP_ROLE_WORKER ||
      layout.lane_id >= 3 || layout.slot_id >= 3 || layout.slot_payload_size < sizeof(struct sign_packet) ||
      group_pmp_yxstm_query_slot_info(&info, layout.lane_id, layout.slot_id)) goto out;
  if (get_sealing_key(&seal, sizeof(seal), domain, sizeof(domain)) ||
      !sign_derive_key(seal.key, sizeof(seal.key), priv, pub)) goto out;
  sign_wipe(&seal, sizeof(seal));
  if (copy_to_shared_utm(SIGN_WORKER_READY_OFFSET, &ready, sizeof(ready))) goto out;
  for (;;) {
    struct keystone_yxstm_slot_command cmd;
    struct sign_packet packet;
    volatile uint8_t* shared;
    memset(&cmd, 0, sizeof(cmd));
    cmd.operation = KEYSTONE_YXSTM_SLOT_WORKER_WAIT_READY;
    cmd.lane_id = layout.lane_id; cmd.slot_id = layout.slot_id;
    uint64_t wait_begin=sign_diag_now(),wait_return,acquire_begin,acquire_return,done_begin,done_return;
    if (group_pmp_yxstm_slot_command(&cmd) || cmd.result != KEYSTONE_YXSTM_SLOT_RESULT_READY ||
        cmd.payload_size != sizeof(packet) || cmd.batch_id != batch + 1 ||
        cmd.task_id != layout.slot_id * 3 + layout.lane_id + 1) goto out;
    wait_return=sign_diag_now();
    cmd.operation = KEYSTONE_YXSTM_SLOT_WORKER_COMPUTE_ACQUIRE;
    cmd.permissions = KEYSTONE_YXSTM_PERM_R | KEYSTONE_YXSTM_PERM_W;
    acquire_begin=sign_diag_now();
    if (group_pmp_yxstm_slot_command(&cmd) || cmd.state != YXSTM_SLOT_COMPUTING) goto out;
    acquire_return=sign_diag_now();
    shared = group_pmp_mixed_slot_payload(&layout, layout.lane_id, info.slot_offset);
    memcpy(&packet, (const void*)(uintptr_t)shared, sizeof(packet));
    if (packet.magic != SIGN_MAGIC || packet.version != SIGN_VERSION ||
        packet.worker + 1 != cmd.task_id || packet.batch != cmd.batch_id ||
        (packet.operation != SIGN_OP_SIGN && packet.operation != SIGN_OP_STOP &&
         !(packet.operation>SIGN_POOL_HOME_BASE && packet.operation<=SIGN_POOL_HOME_BASE+KEYSTONE_RESERVE_MAX))) goto out;
    if (packet.operation != SIGN_OP_STOP) {
      if (!sign_request_valid(&packet.request, cmd.sequence) ||
          packet.response.id != packet.request.id || packet.response.worker != packet.worker) goto out;
      packet.response.start_tick = group_pmp_rdtime();
      if (!sign_message(priv, packet.request.input, packet.request.input_size, packet.response.signature)) goto out;
      packet.response.finish_tick = group_pmp_rdtime();
      sign_diag_record(SD_HOME_WAIT_BEGIN,packet.request.id,packet.batch,wait_begin);
      sign_diag_record(SD_HOME_WAIT_RETURN,packet.request.id,packet.batch,wait_return);
      sign_diag_record(SD_HOME_ACQUIRE_BEGIN,packet.request.id,packet.batch,acquire_begin);
      sign_diag_record(SD_HOME_ACQUIRE_RETURN,packet.request.id,packet.batch,acquire_return);
      sign_diag_record(SD_SIGN_BEGIN,packet.request.id,packet.batch,packet.response.start_tick);
      sign_diag_record(SD_SIGN_END,packet.request.id,packet.batch,packet.response.finish_tick);
      memcpy(packet.response.public_key, pub, sizeof(pub));
    }
    memcpy((void*)(uintptr_t)shared, &packet, sizeof(packet));
    __sync_synchronize();
    cmd.operation = KEYSTONE_YXSTM_SLOT_WORKER_COMPUTE_DONE;
    cmd.digest = packet.batch; /* Nonzero protocol receipt, not a cryptographic MAC. */
    done_begin=sign_diag_now();
    if (group_pmp_yxstm_slot_command(&cmd) || cmd.state != YXSTM_SLOT_DONE || cmd.permissions) goto out;
    done_return=sign_diag_now();
    sign_diag_record(SD_HOME_DONE_BEGIN,packet.request.id,packet.batch,done_begin);
    sign_diag_record(SD_HOME_DONE_RETURN,packet.request.id,packet.batch,done_return);
    ++batch;
    if (packet.operation == SIGN_OP_STOP) break;
    if (packet.operation>SIGN_POOL_HOME_BASE &&
        run_prepared(&layout,batch,packet.operation-SIGN_POOL_HOME_BASE,packet.response.start_tick,
                     packet.response.finish_tick,packet.request.id,done_begin,done_return,priv,pub)) goto out;
  }
  rc = sign_diag_finish() ? 1 : 0;
out:
  sign_wipe(&seal, sizeof(seal)); sign_wipe(priv, sizeof(priv));
  return rc;
}

int main(void) {
  return sign_diag_run(sign_worker_run);
}
