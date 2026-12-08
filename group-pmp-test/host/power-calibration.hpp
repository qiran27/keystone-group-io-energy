#ifndef KEYSTONE_POWER_CALIBRATION_HPP
#define KEYSTONE_POWER_CALIBRATION_HPP
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace PowerCalibration {
static const char marker[] __attribute__((used)) = "keystone-fixed-calibration-v1";
inline bool conditional_requested() {
  const char* p=std::getenv("GROUP_PMP_POWER_CALIBRATION");
  return p && std::string(p)=="conditional-v1";
}
inline bool requested() {
  const char* p=std::getenv("GROUP_PMP_POWER_CALIBRATION");
  return p && (std::string(p)=="fixed-v1" || conditional_requested());
}
// Progress only: no frequency writes, policy scores or synthetic power values.
struct Recorder {
  struct Row { uint64_t raw, arrived, admitted, completed; };
  static uint64_t period() { return UINT64_C(200000000); }
  bool enabled=false;
  uint64_t begin_ns=0,end_ns=0,idle_begin=0,idle_end=0,next_ns=0,dropped=0,total=0;
  unsigned khz=0,workers=3;
  std::string prefix,unit,policy;
  std::vector<Row> rows;
  void verify() const {
    for (const char* name:{"scaling_min_freq","scaling_max_freq","scaling_cur_freq"}) {
      unsigned n=0;
      if (!(std::ifstream(policy+"/"+name)>>n) || n!=khz)
        throw std::runtime_error("calibration requires a verified fixed shared frequency");
    }
    std::ifstream list(policy+"/related_cpus");
    std::set<unsigned> cpus; unsigned cpu;
    while (list>>cpu) cpus.insert(cpu);
    if (cpus!=std::set<unsigned>({0,1,2,3}))
      throw std::runtime_error("calibration requires shared CPU0-3 policy");
  }
  void init(const std::string& out,const std::string& units,uint64_t amount,
            unsigned workers,const std::string& path="/sys/devices/system/cpu/cpufreq/policy0") {
    if (!requested()) return;
    const char* f=std::getenv("GROUP_PMP_CPU_FREQ_KHZ");
    const std::string value=f ? f : "";
    const bool conditional=conditional_requested() && units=="requests";
    if ((conditional ? (workers<1 || workers>9) : workers!=3) ||
        (value!="375000" && value!="500000" && value!="750000" && value!="1500000"))
      throw std::runtime_error("calibration requires supported topology and an explicit fixed OPP");
    this->workers=workers;
    khz=static_cast<unsigned>(std::stoul(value)); prefix=out; unit=units; total=amount; policy=path;
    verify(); rows.reserve(20000); enabled=true;
  }
  void start(uint64_t raw,uint64_t arrived) {
    if (!enabled) return;
    begin_ns=raw; sample(raw,arrived,0,0,true);
  }
  void sample(uint64_t raw,uint64_t arrived,uint64_t admitted,uint64_t completed,bool force=false) {
    if (!enabled || (!force && raw<next_ns)) return;
    if (raw<begin_ns || completed>admitted || admitted>arrived || arrived>total ||
        (!rows.empty() && (raw<rows.back().raw || arrived<rows.back().arrived ||
         admitted<rows.back().admitted || completed<rows.back().completed)))
      throw std::runtime_error("invalid calibration progress");
    next_ns=raw+period();
    if (rows.size()==20000) { ++dropped; return; }
    rows.push_back({raw,arrived,admitted,completed});
  }
  bool dump(bool valid) const {
    if (!enabled) return true;
    std::ofstream out(prefix+"-calibration.csv"),meta(prefix+"-calibration.meta");
    out<<"raw_ns,arrived,admitted,completed\n";
    for (const auto& r:rows) out<<r.raw<<','<<r.arrived<<','<<r.admitted<<','<<r.completed<<'\n';
    const bool complete=valid && !dropped && begin_ns && end_ns>begin_ns && !rows.empty() && rows.back().completed==total;
    meta<<"schema="<<marker<<"\nunit="<<unit<<"\nworkers="<<workers
        <<"\nlanes="<<(workers<3 ? workers : 3)<<"\nworkers_per_lane="<<((workers+2)/3)<<'\n'
        <<"fixed_khz="<<khz<<"\nfrequency_controller=disabled\npower_source=external-meter-required\n"
        <<"driver_flags=N/Y/Y\nprogress_period_ns="<<period()<<"\ntrace_dropped="<<dropped
        <<"\ntotal="<<total<<"\nwindow_begin_raw_ns="<<begin_ns<<"\nwindow_end_raw_ns="<<end_ns
        <<"\nresident_idle_begin_raw_ns="<<idle_begin<<"\nresident_idle_end_raw_ns="<<idle_end
        <<"\nvalid="<<complete<<'\n';
    out.close(); meta.close();
    return bool(out) && bool(meta) && complete;
  }
};
}
#endif
