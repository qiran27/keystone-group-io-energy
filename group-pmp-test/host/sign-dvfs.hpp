#ifndef KEYSTONE_SIGN_SERVICE_POLICY_HPP
#define KEYSTONE_SIGN_SERVICE_POLICY_HPP
#include "../signing/request-backlog.h"
#include <vector>
// Included in the runner namespace. The wrapper owns the policy session;
// setup, verification and teardown keep their original governor.
struct SignServicePolicy {
  std::string dir;
  bool active=false;
  unsigned requested=0;

  std::string read(const char* name) const {
    std::string s;
    if (!(std::ifstream(dir+"/"+name)>>s))
      throw std::runtime_error(std::string("cannot read CPUFreq ")+name);
    return s;
  }
  void write_checked(const char* name,const std::string& value) const {
    std::ofstream f(dir+"/"+name);
    f<<value<<'\n';
    f.close();
    if (!f || read(name)!=value)
      throw std::runtime_error(std::string("CPUFreq rejected ")+name+"="+value);
  }
  template<class Model>
  void init(const std::string& path,const Model& model) {
    dir=path;
    std::ifstream list(dir+"/scaling_available_frequencies"), cpus(dir+"/related_cpus"),
                  govs(dir+"/scaling_available_governors");
    std::set<unsigned> available, related;
    unsigned n;
    while (list>>n) available.insert(n);
    while (cpus>>n) related.insert(n);
    std::string g;
    bool userspace=false;
    while (govs>>g) if (g=="userspace") userspace=true;
    if (!userspace || related!=std::set<unsigned>({0,1,2,3}) ||
        read("scaling_governor")!="ondemand" || read("scaling_min_freq")!="375000" ||
        read("scaling_max_freq")!="1500000")
      throw std::runtime_error("expected full four-CPU policy0 range and userspace governor");
    for (unsigned f : model.khz)
      if (!available.count(f)) throw std::runtime_error("missing modeled CPUFreq OPP");
  }
  void set(unsigned khz) {
    if (!active) {
      active=true; // Even a failed readback must run restoration.
      write_checked("scaling_governor","userspace");
    }
    if (requested!=khz) {
      write_checked("scaling_setspeed",std::to_string(khz));
      requested=khz;
    }
  }
  void restore() {
    if (!active) return;
    write_checked("scaling_governor","ondemand");
    requested=0; active=false;
  }
};

// Both traces share one clock. The overlay trace records actual command changes.
struct SignBacklogRun : SignBacklog {
  unsigned initial=0;
  bool controlled=false;
  std::vector<Check> checks;
  uint64_t dropped=0;

  template<class Model>
  void prepare(SignServicePolicy& policy, const Model& model,
               uint64_t interval,uint64_t deadline,FILE* meta) {
    const unsigned forecast=model.khz[model.opp];
    if (controlled) policy.set(low);
    unsigned before=0;
    if (!(std::ifstream(policy.dir+"/scaling_cur_freq")>>before) ||
        (controlled && before!=low))
      throw std::runtime_error("cannot verify signing start OPP");
    if (beta_pct && start(before,forecast,model.startup_feasible_mask,
                       model.capacity[2],deadline,interval)) checks.reserve(4096);
    initial=active ? before : forecast;
    if (beta_pct)
      std::fprintf(meta,"backlog_beta=0.%02u\nbacklog_up=%u\nbacklog_down=%u\n",beta_pct,up,down);
    else
      std::fprintf(meta,"backlog_beta=\nbacklog_up=\nbacklog_down=\n");
    std::fprintf(meta,"backlog_revision=%s\nbacklog_start=%s\n"
        "backlog_start_read_khz=%u\nbacklog_entered=%u\nbacklog_period_ms=%u\n"
        "backlog_capacity750_rps=%.9f\nbacklog_confirm=1\n"
        "dvfs_model_initial_khz=%u\ndvfs_initial_khz=%u\n"
        "dvfs_command_stream=%s\n",revision(),controlled?"controlled-750":"natural",
        before,unsigned(active),model.window_ms,model.capacity[2],forecast,initial,
        active?"backlog":"request-dvfs");
  }

  void record(Check& x) {
    if (x.applied_ns && !x.write_rc) {
      if (x.requested==high && !first_up_ns) first_up_ns=x.applied_ns;
      if (x.requested==low && !first_down_ns) first_down_ns=x.applied_ns;
    }
    if (checks.size()<4096) checks.push_back(x); else ++dropped;
  }

  // Reconstruct command residence only after the last receipt. Neither
  // readback nor the once-per-second telemetry is a command timestamp.
  template<class Decisions>
  bool residence(FILE* meta,const Decisions& model_trace,uint64_t input_ns,uint64_t total_ns) const {
    if (!initial || total_ns<input_ns) return false;
    unsigned current=initial,changes=0;
    uint64_t begin=0,input_high=0,total_high=0;
    auto account=[&](uint64_t end,unsigned next) {
      if (end<begin || end>total_ns || (current!=low && current!=high)) return false;
      if (current==high) {
        total_high+=end-begin;
        if (begin<input_ns) input_high+=std::min(input_ns,end)-begin;
      }
      begin=end;
      if (current!=next) ++changes;
      current=next;
      return true;
    };
    if (active) {
      for (const auto& x:checks)
        if (x.write_rc || (x.applied_ns && !account(x.applied_ns,x.requested))) return false;
    } else {
      for (const auto& x:model_trace)
        if (x.apply_ns && !account(x.apply_ns,x.khz)) return false;
    }
    if (!account(total_ns,current)) return false;
    std::fprintf(meta,"backlog_command_changes=%u\ncommand_input_750_ns=%llu\n"
        "command_input_1500_ns=%llu\ncommand_service_750_ns=%llu\ncommand_service_1500_ns=%llu\n",
        changes,(unsigned long long)(input_ns-input_high),(unsigned long long)input_high,
        (unsigned long long)(total_ns-total_high),(unsigned long long)total_high);
    return true;
  }

  bool dump(const std::string& prefix,FILE* meta) const {
    std::fprintf(meta,"backlog_rows=%llu\nbacklog_dropped=%llu\nbacklog_first_up_ns=%llu\n"
        "backlog_first_down_ns=%llu\nbacklog_protection_ns=%llu\nbacklog_protection_triggered=%u\n",
        (unsigned long long)checks.size(),(unsigned long long)dropped,
        (unsigned long long)first_up_ns,(unsigned long long)first_down_ns,
        (unsigned long long)protection_ns,unsigned(protected_high));
    std::ofstream out(prefix+"-backlog.csv");
    out<<"elapsed_ns,window_ns,arrived,master_accepted,received,pending,deadline_cohort_due,"
         "deadline_cohort_late,warning,model_warning,protected_high,input_closed,model_elapsed_ns,"
         "model_target_khz,predicted_feasible_mask,model_reason,up,down,low_count,before_khz,"
         "target_khz,requested_khz,actual_khz,applied_elapsed_ns,write_rc,reason,beta\n";
    for (const auto& x:checks)
      out<<x.ns<<','<<x.span<<','<<x.arrived<<','<<x.accepted<<','<<x.received<<','
         <<x.arrived-x.received<<','<<x.due<<','<<x.late<<','<<x.warning<<','<<x.model_warning
         <<','<<x.protected_high<<','<<x.closed<<','<<x.model_ns<<','<<x.model_khz<<','
         <<x.mask<<','<<x.model_reason<<','<<up<<','<<down<<','<<x.low_count<<','<<x.before
         <<','<<x.target<<','<<x.requested<<','<<x.actual<<','<<x.applied_ns<<','
         <<x.write_rc<<','<<x.reason<<",0."<<beta_pct<<'\n';
    out.close();
    return out && !dropped;
  }
};
#endif
