#ifndef KEYSTONE_SIGN_SYNC_AUDIT_H
#define KEYSTONE_SIGN_SYNC_AUDIT_H
#include "protocol.h"
#include <algorithm>
#include <stdexcept>
#include <vector>
#define SIGN_SYNC_AUDIT_REVISION "sign-sync-audit-v2-20261209"

struct SignSample {
  sign_response response;
  uint64_t submitted_ns, received_ns, receipt_exchange;
};
struct SignSyncAudit {
  uint64_t peak=0, refills=0, witness_a=0, witness_d=0, witness_b=0;
  uint64_t prior_exchange_refills=0, original_wave_refills=0;
};

// After the energy window: Host receipts in exchange E precede all Master
// dispatches tagged E. Do not compare Host timestamps to RISC-V ticks.
static inline SignSyncAudit sign_audit_sync(const std::vector<SignSample>& samples,
                                           unsigned workers) {
  struct Event { uint64_t exchange,id; unsigned kind; };
  std::vector<Event> events;
  events.reserve(samples.size()*2);
  auto require=[](bool ok) { if (!ok) throw std::runtime_error("per-worker Sync invariant failed"); };
  require(workers && workers<=SIGN_MAX_WORKERS);
  for (size_t i=0;i<samples.size();++i) {
    const auto& s=samples[i]; const auto& r=s.response;
    require(r.id==i+1 && r.worker<workers && r.dispatch_exchange<s.receipt_exchange);
    if (r.previous_id) {
      require(r.previous_id<=samples.size() && r.previous_id!=r.id);
      const auto& old=samples[r.previous_id-1];
      require(old.response.worker==r.worker && old.receipt_exchange<=r.dispatch_exchange &&
              old.response.complete_tick<=r.dispatch_tick);
    }
    events.push_back({r.dispatch_exchange,r.id,1});
    events.push_back({s.receipt_exchange,r.id,0});
  }
  std::sort(events.begin(),events.end(),[](const Event& a,const Event& b) {
    if (a.exchange!=b.exchange) return a.exchange<b.exchange;
    if (a.kind!=b.kind) return a.kind<b.kind;
    return a.id<b.id;
  });
  uint64_t active[SIGN_MAX_WORKERS]={},last[SIGN_MAX_WORKERS]={},count=0;
  SignSyncAudit result;
  for (const auto& e:events) {
    const auto& r=samples[e.id-1].response;
    if (!e.kind) {
      require(active[r.worker]==r.id && count);
      active[r.worker]=0; last[r.worker]=r.id; --count;
    } else {
      require(!active[r.worker] && last[r.worker]==r.previous_id);
      if (r.previous_id) {
        ++result.refills;
        bool older=false, same_wave=false;
        const auto& previous=samples[r.previous_id-1].response;
        for (unsigned w=0;w<workers;++w) if (active[w]) {
          const auto& peer=samples[active[w]-1].response;
          // New dispatches in this exchange are not unfinished old peers.
          if (peer.dispatch_exchange>=e.exchange) continue;
          older=true;
          if (peer.dispatch_exchange!=previous.dispatch_exchange) continue;
          same_wave=true;
          if (!result.witness_d) {
            result.witness_a=r.previous_id; result.witness_d=r.id; result.witness_b=active[w];
          }
        }
        result.prior_exchange_refills+=older;
        result.original_wave_refills+=same_wave;
      }
      active[r.worker]=r.id; ++count;
      require(count<=workers);
      result.peak=std::max(result.peak,count);
    }
  }
  require(!count);
  return result;
}
#endif
