#include "../signing/diagnostics-protocol.h"
struct sign_diag_clock { uint64_t before, tick, after; };
static uint64_t sign_diag_tick_read() {
  uint64_t tick=0;
#if defined(__riscv)
  __asm__ volatile("rdtime %0" : "=r"(tick));
#endif
  return tick;
}
static sign_diag_clock sign_diag_clock_read() {
  sign_diag_clock c={monotonic_raw_ns(),0,0};
#if defined(__riscv)
  __asm__ volatile("rdtime %0" : "=r"(c.tick));
#endif
  c.after=monotonic_raw_ns();
  return c;
}

class SignSyncHandoffTrace {
 public:
  uint64_t every, requests, dropped=0;
  std::vector<sign_diag_record> records;
  SignSyncHandoffTrace(uint64_t sample_every,uint64_t n):every(sample_every),requests(n) {
    if (every) records.reserve(SIGN_DIAG_CAPACITY);
  }
  void check_master(const uint8_t* utm) const {
    if (!every) return;
    uint64_t marker=0;
    std::memcpy(&marker,utm+SIGN_SYNC_TRACE_MARKER_OFFSET,sizeof(marker));
    if (marker!=SIGN_SYNC_TRACE_MAGIC) throw std::runtime_error("deploy handoff-trace Master and Host together");
  }
  void record(uint64_t stage,const sign_output& out) {
    if (!every) return;
    uint64_t tick=0;
    for (uint64_t i=0;i<out.count;++i) {
      uint64_t id=out.responses[i].id;
      if (!id || id>requests || (id-1)%every) continue;
      if (records.size()>=SIGN_DIAG_CAPACITY) { ++dropped; continue; }
      if (!tick) tick=sign_diag_tick_read();
      records.push_back({tick,stage,id,out.exchange});
    }
  }
  void dump(const std::string& prefix,FILE* meta) const {
    if (!every) return;
    std::ofstream out(prefix+"-sync-host.csv");
    out<<"schema,tick,stage,id,exchange\n";
    for (const auto& r:records) out<<"1,"<<r.tick<<','<<r.stage<<','<<r.id<<','<<r.batch<<'\n';
    out.flush();
    if (!out) throw std::runtime_error("sync handoff trace output failed");
    std::fprintf(meta,"sync_handoff_trace=%s\nsync_handoff_host_rows=%llu\nsync_handoff_host_dropped=%llu\n",
        SIGN_SYNC_TRACE_REVISION,(unsigned long long)records.size(),(unsigned long long)dropped);
  }
};
static void sign_diag_check(const EnclaveInstance& member,uint64_t every,bool finished) {
  sign_diag_header h;
  const auto* p=static_cast<const uint8_t*>(member.enclave->getSharedBuffer());
  std::memcpy(&h,p+SIGN_DIAG_OUTPUT_OFFSET,sizeof(h));
  if (h.magic!=SIGN_DIAG_MAGIC || h.every!=every || h.count>SIGN_DIAG_CAPACITY ||
      (finished && h.finished!=1)) throw std::runtime_error("deploy diagnostic-capable Master and Workers");
}
static void sign_diag_dump(const std::string& prefix,const std::vector<EnclaveInstance>& members,
                           uint64_t every,sign_diag_clock a,sign_diag_clock b) {
  std::ofstream events(prefix+"-wait-app.csv"),status(prefix+"-wait-app-status.csv"),clock(prefix+"-wait-clock.csv");
  if (!events || !status || !clock) throw std::runtime_error("diagnostic output open");
  events << "schema,member,tick,stage,id,batch\n";
  status << "schema,member,every,count,dropped,finished\n";
  clock << "position,before_raw_ns,tick,after_raw_ns\n";
  clock << "begin," << a.before << ',' << a.tick << ',' << a.after << '\n';
  clock << "end," << b.before << ',' << b.tick << ',' << b.after << '\n';
  for (size_t i=0;i<members.size();++i) {
    sign_diag_check(members[i],every,true);
    const auto* p=static_cast<const uint8_t*>(members[i].enclave->getSharedBuffer());
    sign_diag_header h;
    std::memcpy(&h,p+SIGN_DIAG_OUTPUT_OFFSET,sizeof(h));
    status << "1," << i << ',' << every << ',' << h.count << ',' << h.dropped << ',' << h.finished << '\n';
    for (uint64_t j=0;j<h.count;++j) {
      sign_diag_record r;
      std::memcpy(&r,p+SIGN_DIAG_OUTPUT_OFFSET+sizeof(h)+j*sizeof(r),sizeof(r));
      events << "1," << i << ',' << r.tick << ',' << r.stage << ',' << r.id << ',' << r.batch << '\n';
    }
  }
  events.flush(); status.flush(); clock.flush();
  if (!events || !status || !clock) throw std::runtime_error("diagnostic output write");
}
