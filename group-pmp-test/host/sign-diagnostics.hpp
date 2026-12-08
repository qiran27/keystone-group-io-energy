#include "../signing/diagnostics-protocol.h"
struct sign_diag_clock { uint64_t before, tick, after; };
static sign_diag_clock sign_diag_clock_read() {
  sign_diag_clock c={monotonic_raw_ns(),0,0};
#if defined(__riscv)
  __asm__ volatile("rdtime %0" : "=r"(c.tick));
#endif
  c.after=monotonic_raw_ns();
  return c;
}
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
