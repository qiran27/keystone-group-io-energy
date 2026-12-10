#ifndef KEYSTONE_SIGN_SYNC_MODEL_HPP
#define KEYSTONE_SIGN_SYNC_MODEL_HPP
#include "../signing/request-slo-dvfs.h"
#include <fstream>
#include <sstream>
#include <string>
#include <vector>
#include <set>
#include <stdexcept>

// Frozen offline measurements, never Async coefficients relabeled as Sync.
struct SignSyncModel {
  std::vector<SignCurves::Point> points;
  SignCurves::Table table={nullptr,0,0,0,0,0,0};
  double capacity[4]={};
  std::string source_sha256;
  static const char* revision() { return "sign-sync-frozen-curves-v1"; }
  static std::vector<double> numbers(const std::string& line,size_t count) {
    std::vector<double> out;
    std::istringstream row(line); std::string token;
    while(std::getline(row,token,',')) {
      std::istringstream value(token); double x; char extra;
      if(!(value>>x) || (value>>extra) || !std::isfinite(x))
        throw std::runtime_error("invalid Sync calibration number");
      out.push_back(x);
    }
    if(out.size()!=count || (!line.empty() && line.back()==','))
      throw std::runtime_error("invalid Sync calibration columns");
    return out;
  }
  void load(const char* path) {
    if(!path || !*path) throw std::runtime_error("Sync+algorithm requires --sync-model with measured Sync K0 N/Y/Y calibration");
    std::ifstream in(path); std::string line;
    auto next=[&]() {
      if(!std::getline(in,line) || line.size()>512) throw std::runtime_error("incomplete/oversized Sync model");
      if(!line.empty() && line.back()=='\r') line.pop_back();
    };
    next(); if(line!=revision()) throw std::runtime_error("wrong Sync model revision");
    next(); source_sha256=line;
    if(line.size()!=64 || line.find_first_not_of("0123456789abcdef")!=std::string::npos)
      throw std::runtime_error("invalid Sync model provenance");
    next(); const auto cfg=numbers(line,5);
    // This study freezes the same work/context; D remains a runtime parameter.
    if(cfg!=std::vector<double>({18000,256,10,95,200}))
      throw std::runtime_error("Sync calibration context must be N18000, bytes256, burst10, P95, W200ms");
    next(); auto cap=numbers(line,4);
    for(unsigned f=0;f<4;++f) {
      if(!(cap[f]>0) || cap[f]>1000000) throw std::runtime_error("invalid Sync capacity");
      capacity[f]=cap[f];
    }
    points.clear(); std::set<std::pair<unsigned,double>> keys;
    while(std::getline(in,line)) {
      if(!line.empty() && line.back()=='\r') line.pop_back();
      if(line.size()>512 || points.size()>=256) throw std::runtime_error("Sync table too large");
      auto v=numbers(line,6);
      if(v[0]<0 || v[0]>3 || v[0]!=std::floor(v[0]) || v[1]<=0 || v[2]<0 ||
          v[3]<=0 || v[4]<=0 || v[5]<3 || v[5]>1000 || v[5]!=std::floor(v[5]))
        throw std::runtime_error("invalid measured Sync point");
      const unsigned f=static_cast<unsigned>(v[0]);
      if(!keys.insert({f,v[1]}).second) throw std::runtime_error("duplicate Sync point");
      points.push_back({f,v[1],v[2],v[3],v[4],static_cast<unsigned>(v[5])});
    }
    if(points.empty() || !in.eof()) throw std::runtime_error("empty/unreadable Sync table");
    for(unsigned f=0;f<4;++f) {
      bool found=false;
      for(const auto& p:points) if(p.opp==f) found=true;
      if(!found) throw std::runtime_error("Sync model lacks an OPP measurement");
    }
    table={points.data(),points.size(),256,10,95,200,18000};
  }
  void apply(sign_slo_dvfs& model,unsigned workers,unsigned bytes,unsigned burst,
             unsigned percentile,unsigned window,uint64_t requests) const {
    if(workers!=3 || bytes!=table.bytes || burst!=table.burst || percentile!=table.percentile ||
        window!=table.window_ms || requests!=table.reference_requests || points.empty())
      throw std::runtime_error("Sync model does not match this three-Worker N18000 experiment");
    for(unsigned f=0;f<4;++f) model.capacity[f]=model.prior[f]=capacity[f];
    model.curve_table(table); model.sync_reference=true;
  }
};
#endif
