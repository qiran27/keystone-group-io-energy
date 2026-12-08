#ifndef KEYSTONE_SQLITE_ENERGY_DVFS_HPP
#define KEYSTONE_SQLITE_ENERGY_DVFS_HPP
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>
#include "shared/sm_call.h"
#include "../eapp/sqlite-energy-progress.h"
#include "../eapp/group-pmp-mixed-shared.h"
#include "sqlite-batch-energy-model.hpp"
#include "sqlite-batch-energy-priors.h"
#include "sign-dvfs.hpp"
#include "power-calibration.hpp"

namespace SqliteEnergy {
static const volatile char marker[] __attribute__((used)) = SQLITE_ENERGY_MARKER;
static const char tuning_marker[] __attribute__((used)) = "sqlite-paper-energy-v1";
inline bool requested() {
  const char* value=std::getenv("GROUP_PMP_SQLITE_ENERGY_ALGO");
  return (value && *value) || PowerCalibration::requested();
}
// Progress validates the execution, but never changes the full-batch OPP plan.
struct WorkModel {
  enum { poll_ms=100 };
  BatchModel model;
  uint64_t total=0, last_ns=0, last_done=0, last_admitted=0;
  unsigned workload_id=0,workers=0,lanes=0,max_per_lane=0;
  bool profile_matched=false;
  std::string cache,cipher;
  void init(unsigned worker_count,unsigned lane_count,unsigned depth,uint64_t bytes,unsigned workload=1,
            const std::string& cache_mode="unknown",const std::string& cipher_name="unknown") {
    workers=worker_count; lanes=lane_count; max_per_lane=depth;
    if (!workers || workers>GROUP_PMP_MIXED_MAX_WORKERS || !lanes || lanes>3 || lanes>workers ||
        !depth || depth>GROUP_PMP_MIXED_MAX_LANE_DEPTH || workers>lanes*depth || bytes<4096 ||
        workload<1 || workload>8)
      throw std::runtime_error("unsupported SQLite energy topology/work size");
    total=bytes;
    last_ns=last_done=last_admitted=0;
    workload_id=workload;
    cache=cache_mode; cipher=cipher_name;
    const auto& profile=SqliteBatchPriors::profiles[workload-1];
    profile_matched=workers==3 && lanes==3 && depth==1 && bytes==profile.bytes &&
                    cache=="cold" && cipher=="aes-ecb-128";
    // No invented linear Worker scaling. Unmatched configurations are labeled
    // transferred estimates and need matched calibration for an optimum claim.
    model.select(bytes,profile.power_mw,profile.bytes_s);
  }
  void update(uint64_t ns,uint64_t done,uint64_t admitted) {
    if (ns<last_ns || done<last_done || admitted<last_admitted ||
        done>admitted || admitted>total) throw std::runtime_error("invalid SQLite progress");
    last_ns=ns; last_done=done; last_admitted=admitted;
  }
};

struct Source {
  const sqlite_energy_progress* wire;
  uint64_t worker, bytes, last_done=0, last_admitted=0;
  Source(const void* base,size_t size,uint64_t id,uint64_t total)
      : wire(nullptr),worker(id),bytes(total) {
    if (!base || size<SQLITE_ENERGY_OFFSET+sizeof(*wire))
      throw std::runtime_error("SQLite progress UTM bounds");
    wire=reinterpret_cast<const sqlite_energy_progress*>(
        static_cast<const uint8_t*>(base)+SQLITE_ENERGY_OFFSET);
  }
  void read(uint64_t& done,uint64_t& admitted) {
    if (__atomic_load_n(&wire->magic,__ATOMIC_ACQUIRE)!=SQLITE_ENERGY_MAGIC ||
        wire->worker!=worker || wire->total_bytes!=bytes)
      throw std::runtime_error("missing/stale SQLite Worker energy progress ABI");
    const uint64_t d=__atomic_load_n(&wire->completed_bytes,__ATOMIC_ACQUIRE);
    const uint64_t a=__atomic_load_n(&wire->admitted_bytes,__ATOMIC_ACQUIRE);
    if (d<last_done || a<last_admitted || d>a || a>bytes)
      throw std::runtime_error("nonmonotonic/out-of-bounds SQLite progress");
    last_done=d; last_admitted=a; done+=d; admitted+=a;
  }
};

class Session {
  struct Row {
    uint64_t raw,done,admitted;
    unsigned requested,observed;
  };
  bool enabled=false,started=false,finished=false;
  uint64_t start_ns=0,next_ns=0,dropped=0;
  std::string prefix;
  WorkModel work;
  SignServicePolicy policy;
  PowerCalibration::Recorder calibration;
  std::vector<Source> sources;
  std::vector<Row> rows;
public:
  bool active() const { return enabled && started && !finished; }
  void init(unsigned workers,unsigned lanes,unsigned depth,uint64_t bytes,
            const std::string& output,const std::vector<Source>& inputs,
            const std::string& policy_path="/sys/devices/system/cpu/cpufreq/policy0",unsigned workload=1,
            const std::string& cache="unknown",const std::string& cipher="unknown") {
    const char* algo=std::getenv("GROUP_PMP_SQLITE_ENERGY_ALGO");
    if (algo && *algo && std::string(algo)!="paper-energy-v1")
      throw std::runtime_error("unsupported SQLite energy model; rebuild matching wrapper and runner");
    work.init(workers,lanes,depth,bytes,workload,cache,cipher);
    if (inputs.size()!=workers || output.empty())
      throw std::runtime_error("SQLite energy output/Worker mismatch");
    uint64_t sum=0;
    for (const auto& source:inputs) sum+=source.bytes;
    if (sum!=bytes) throw std::runtime_error("SQLite energy total mismatch");
    sources=inputs; prefix=output; rows.reserve(20000);
    if (PowerCalibration::requested()) {
      if (lanes!=3 || depth!=1)
        throw std::runtime_error("calibration requires three lanes with one Worker each");
      const char* algo=std::getenv("GROUP_PMP_SQLITE_ENERGY_ALGO");
      if (algo && *algo) throw std::runtime_error("calibration cannot run with SQLite frequency controller");
      calibration.init(output,"bytes",bytes,workers,policy_path);
    } else {
      policy.init(policy_path,work.model);
      if (!work.profile_matched)
        std::cerr<<"[sqlite-energy] transferred three-Worker calibration estimate; matched profile unavailable\n";
    }
    enabled=true;
  }
  bool arm() {
    if (!enabled) return true;
    try {
      uint64_t done=0,admitted=0;
      for (auto& source:sources) source.read(done,admitted);
      if (done || admitted) throw std::runtime_error("SQLite work started before window");
      if (calibration.enabled) calibration.verify();
      else policy.set(work.model.khz[work.model.opp]);
      return true;
    } catch (const std::exception& e) { std::cerr<<"[sqlite-energy] "<<e.what()<<'\n'; return false; }
  }
  void begin(uint64_t raw) {
    if (enabled) {
      started=true; start_ns=raw; next_ns=raw;
      calibration.start(raw,work.total);
    }
  }
  bool poll(uint64_t raw) {
    if (!active() || raw<next_ns) return true;
    next_ns=raw+WorkModel::poll_ms*UINT64_C(1000000);
    try {
      uint64_t done=0,admitted=0;
      for (auto& source:sources) source.read(done,admitted);
      if (calibration.enabled) {
        calibration.sample(raw,work.total,admitted,done);
        return true;
      }
      work.update(raw-start_ns,done,admitted);
      Row row{};
      row.raw=raw; row.done=done; row.admitted=admitted;
      row.requested=policy.requested;
      row.observed=static_cast<unsigned>(std::stoul(policy.read("scaling_cur_freq")));
      if (rows.size()<20000) rows.push_back(row); else ++dropped;
      return true;
    } catch (const std::exception& e) { std::cerr<<"[sqlite-energy] "<<e.what()<<'\n'; return false; }
  }
  uint64_t wait_ms(uint64_t raw) const {
    if (!active()) return 1000;
    return next_ns>raw ? std::max(UINT64_C(1),(next_ns-raw+999999)/1000000) : 1;
  }
  bool finish(uint64_t raw,bool valid) {
    if (!enabled || finished) return true;
    finished=true;
    bool ok=true;
    try { policy.restore(); }
    catch (const std::exception& e) { std::cerr<<"[sqlite-energy] restore failed: "<<e.what()<<'\n'; ok=false; }
    if (!started) return ok;
    uint64_t done=0,admitted=0;
    try {
      for (auto& source:sources) source.read(done,admitted);
      if (valid && (done!=work.total || admitted!=work.total))
        throw std::runtime_error("SQLite final byte progress mismatch");
    } catch (const std::exception& e) { std::cerr<<"[sqlite-energy] "<<e.what()<<'\n'; ok=false; }
    if (calibration.enabled) {
      try {
        calibration.verify();
        calibration.sample(raw,work.total,admitted,done,true);
        calibration.end_ns=raw;
      } catch (const std::exception& e) { std::cerr<<"[sqlite-energy] "<<e.what()<<'\n'; ok=false; }
      return calibration.dump(valid && ok) && ok;
    }
    std::ofstream trace(prefix+".csv"),meta(prefix+".meta"),plan(prefix+"-plan.csv");
    trace<<"raw_ns,completed_bytes,admitted_bytes,requested_khz,observed_khz\n";
    for (const auto& r:rows) {
      trace<<r.raw<<','<<r.done<<','<<r.admitted<<','<<r.requested<<','<<r.observed<<'\n';
    }
    const auto& profile=SqliteBatchPriors::profiles[work.workload_id-1];
    plan<<std::setprecision(17)
        <<"frequency_khz,full_window_power_w,full_window_bytes_s,predicted_seconds,predicted_energy_j,joules_per_byte,selected,calibration_runs,frequency_gap_runs\n";
    for (unsigned f=0;f<BatchModel::count;++f)
      plan<<work.model.khz[f]<<','<<work.model.power_mw[f]/1000<<','<<work.model.bytes_s[f]<<','
          <<work.model.seconds[f]<<','<<work.model.energy_j[f]<<','<<work.model.joules_per_byte[f]<<','
          <<(f==work.model.opp)<<','<<profile.samples[f]<<','<<profile.frequency_gap_runs[f]<<'\n';
    meta<<std::setprecision(17)
        <<"schema=2\nadapter="<<SQLITE_ENERGY_MARKER<<"\nmodel=sqlite-paper-energy-v1\nscheduler=common-energy-sched-v2\nunit_bytes=1\n"
        <<"objective=argmin-full-window-power-over-throughput\nslo_enabled=0\nselection=once-before-whole-workload\nonline_learning=0\n"
        <<"power_coefficients=full-window-board-average-mw\nthroughput_coefficients=full-window-effective-bytes-s\n"
        <<"aggregation=sum-energy-over-sum-time_and_sum-bytes-over-sum-time\ncalibration="<<SqliteBatchPriors::revision
        <<"\ncalibration_sha256="<<SqliteBatchPriors::source_sha256
        <<"\npower_quality="<<SqliteBatchPriors::power_quality
        <<"\nworkload="<<profile.name
        <<"\ncalibration_workers=3\ncalibration_lanes=3\ncalibration_max_per_lane=1\ncalibration_bytes="<<profile.bytes
        <<"\ncalibration_cache=cold\ncalibration_cipher=aes-ecb-128\n"
        <<"topology_calibrated="<<(work.workers==3 && work.lanes==3 && work.max_per_lane==1)
        <<"\nprofile_matched="<<work.profile_matched
        <<"\ncoefficient_scope="<<(work.profile_matched ? "matched-measurements" : "transferred-estimate")
        <<"\ncache="<<work.cache<<"\ncipher="<<work.cipher
        <<"\nselected_khz="<<work.model.khz[work.model.opp]
        <<"\npredicted_energy_j="<<work.model.energy_j[work.model.opp]
        <<"\nprediction_is_measured_energy=0"
        <<"\ntuning="<<tuning_marker
        <<'\n'
        <<"window_start_raw_ns="<<start_ns<<"\nwindow_end_raw_ns="<<raw<<"\ntotal_bytes="<<work.total
        <<"\ncompleted_bytes="<<done<<"\nadmitted_bytes="<<admitted<<"\nworkers="<<work.workers
        <<"\nlanes="<<work.lanes<<"\nmax_per_lane="<<work.max_per_lane
        <<"\ntrace_dropped="<<dropped<<"\ncontroller_complete="<<(valid && ok)
        <<"\nvalidity_source=matching-window-CSV-VALID-row\n";
    trace.close(); meta.close(); plan.close();
    return ok && bool(trace) && bool(meta) && bool(plan);
  }
  ~Session() {
    // Also covers failed startup and exception unwinding. The shell owns the
    // original pre-session policy snapshot and performs a second recovery layer.
    try { policy.restore(); } catch (...) { std::cerr<<"[sqlite-energy] CPUFreq recovery required\n"; }
  }
};
}
#endif
