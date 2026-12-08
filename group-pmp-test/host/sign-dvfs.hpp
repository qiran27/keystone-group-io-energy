#ifndef KEYSTONE_SIGN_SERVICE_POLICY_HPP
#define KEYSTONE_SIGN_SERVICE_POLICY_HPP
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
#endif
