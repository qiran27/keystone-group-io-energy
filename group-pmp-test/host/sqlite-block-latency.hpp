#ifndef SQLITE_BLOCK_LATENCY_HOST_HPP
#define SQLITE_BLOCK_LATENCY_HOST_HPP
#include "../eapp/sqlite-block-latency.h"
#include "../eapp/group-pmp-sqlite-vfs-shared.h"
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <set>
#include <string>
#include <utility>
#include <vector>
namespace SqliteBlockLatency {
static const volatile char marker[] __attribute__((used)) = SQLITE_BLOCK_LATENCY_MARKER;
inline bool enabled() {
  const char* p = std::getenv("GROUP_PMP_SQLITE_BLOCK_LATENCY");
  return p && !std::strcmp(p, "1");
}
inline bool export_trace(const std::string& path,
    const std::vector<std::pair<const void*,size_t>>& buffers,
    const std::vector<uint64_t>& assigned, uint64_t hz, uint64_t workload) {
  if (!hz || !workload || buffers.empty() || buffers.size()!=assigned.size() ||
      std::ifstream(path).good()) return false;
  std::vector<sqlite_block_trace> traces(buffers.size());
  for (size_t w=0; w<buffers.size(); ++w) {
    if (!buffers[w].first || buffers[w].second <
        GROUP_PMP_SQLITE_VFS_BUFFER0_OFFSET+sizeof(sqlite_block_trace)) return false;
    auto& t=traces[w];
    std::memcpy(&t, static_cast<const uint8_t*>(buffers[w].first)+
        GROUP_PMP_SQLITE_VFS_BUFFER0_OFFSET, sizeof(t));
    if (t.magic!=SQLITE_BLOCK_LATENCY_MAGIC || t.version!=1 || t.dropped ||
        !t.count || t.count>SQLITE_BLOCK_LATENCY_MAX) return false;
    uint64_t bytes=0, last[2]={0,0}; std::set<uint64_t> generations;
    for (uint64_t i=0;i<t.count;++i) {
      const auto& e=t.events[i];
      if (e.ring_slot>=2 || !e.generation || !generations.insert(e.generation).second ||
          !e.descriptors || e.descriptors>GROUP_PMP_SQLITE_VFS_BATCH_MAX ||
          !e.bytes || e.bytes>GROUP_PMP_SQLITE_VFS_BUFFER_BYTES ||
          bytes>assigned[w] || e.bytes>assigned[w]-bytes || !e.prepare_ticks ||
          e.prepare_ticks<last[e.ring_slot] || e.submit_ticks<e.prepare_ticks ||
          e.complete_ticks<e.submit_ticks) return false;
      bytes+=e.bytes; last[e.ring_slot]=e.complete_ticks;
    }
    if (bytes!=assigned[w]) return false;
  }
  std::ofstream out(path);
  out << "schema,workload,worker,generation,ring_slot,descriptors,bytes,prepare_ticks,submit_ticks,complete_ticks,timebase_hz,latency_ns,energy_comparison_eligible\n";
  for (size_t w=0;w<traces.size();++w) for (uint64_t i=0;i<traces[w].count;++i) {
    const auto& e=traces[w].events[i];
    const uint64_t ns=static_cast<uint64_t>((e.complete_ticks-e.prepare_ticks)*1000000000.0L/hz);
    out<<1<<','<<workload<<','<<w<<','<<e.generation<<','<<e.ring_slot<<','
       <<e.descriptors<<','<<e.bytes<<','<<e.prepare_ticks<<','<<e.submit_ticks<<','
       <<e.complete_ticks<<','<<hz<<','<<ns<<",0\n";
  }
  out.close(); return !out.fail();
}
}
#endif
