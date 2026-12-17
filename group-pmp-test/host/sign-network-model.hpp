#ifndef KEYSTONE_SIGN_NETWORK_MODEL_HPP
#define KEYSTONE_SIGN_NETWORK_MODEL_HPP
#include "sign-sync-model.hpp"

// Network models are separate artifacts. Missing data never means reuse the
// local replay priors. The builder accepts measured, aligned energy only.
struct SignNetworkModel : SignSyncModel {
  static const char* revision() { return "sign-http-interpolation-curves-v1"; }
  bool placeholder=false;
  std::string format_revision=revision();
  void load(const char* path,const std::string& mode,const std::string& workload="sign",bool allow_placeholder=false) {
    if(!path || !*path) throw std::runtime_error("HTTP algorithm requires newly calibrated --network-model");
    std::ifstream in(path); std::string line;
    auto next=[&]() { if(!std::getline(in,line) || line.size()>512) throw std::runtime_error("network model truncated");
                     if(!line.empty() && line.back()=='\r') line.pop_back(); };
    next(); if(line!=(workload=="sign" ? revision() : "web-http-interpolation-curves-v1")) throw std::runtime_error("network model revision mismatch");
    format_revision=line;
    if(workload!="sign") {
      next(); if(line!=workload) throw std::runtime_error("model workload mismatch");
      next(); placeholder=line=="placeholder";
      if(line!="measured" && !placeholder) throw std::runtime_error("invalid model provenance kind");
      if(placeholder && !allow_placeholder) throw std::runtime_error("placeholder requires explicit opt-in; not experimental evidence");
    }
    next(); source_sha256=line;
    if(line.size()!=64 || line.find_first_not_of("0123456789abcdef")!=std::string::npos)
      throw std::runtime_error("network model missing provenance");
    next(); if(line!=mode) throw std::runtime_error("network Sync/Async calibration mismatch");
    const unsigned bytes=workload=="json"?0:256;
    next(); if(numbers(line,5)!=std::vector<double>({18000,double(bytes),10,95,200}))
      throw std::runtime_error("network model context mismatch");
    next(); auto cap=numbers(line,4);
    for(unsigned f=0;f<4;++f) { if(cap[f]<=0 || cap[f]>1000000) throw std::runtime_error("network capacity invalid"); capacity[f]=cap[f]; }
    std::set<std::pair<unsigned,double>> keys;
    while(std::getline(in,line)) {
      if(!line.empty() && line.back()=='\r') line.pop_back();
      if(line.size()>512 || points.size()>=512) throw std::runtime_error("network table bound");
      const auto v=numbers(line,6);
      if(v[0]<0 || v[0]>3 || v[0]!=std::floor(v[0]) || v[1]<100 || v[1]>2000 ||
         v[2]<0 || v[3]<=0 || v[4]<=0 || (placeholder ? v[5]!=0 : v[5]<3) || v[5]>1000 || v[5]!=std::floor(v[5]))
        throw std::runtime_error("invalid network measurement");
      const unsigned f=static_cast<unsigned>(v[0]);
      if(!keys.insert({f,v[1]}).second) throw std::runtime_error("duplicate network curve point");
      points.push_back({f,v[1],v[2],v[3],v[4],static_cast<unsigned>(v[5])});
    }
    for(unsigned f=0;f<4;++f) for(unsigned rate=100;rate<=2000;rate+=100)
      if(!keys.count({f,rate})) throw std::runtime_error("network model requires measured 100..2000 grid, no exterior inference");
    if(!in.eof()) throw std::runtime_error("network model read failure");
    table={points.data(),points.size(),bytes,10,95,200,18000};
  }
  void apply_network(sign_slo_dvfs& model,unsigned workers,unsigned bytes,unsigned burst,
                     unsigned percentile,unsigned window,uint64_t requests,bool sync) const {
    if(!workers || workers>9 || bytes!=table.bytes || burst!=table.burst || percentile!=table.percentile ||
       window!=table.window_ms || requests!=table.reference_requests) throw std::runtime_error("network model runtime context mismatch");
    for(unsigned f=0;f<4;++f) model.capacity[f]=model.prior[f]=capacity[f];
    model.curve_table(table); model.sync_reference=sync;
    model.placeholder_curves=placeholder;
  }
};
#endif
