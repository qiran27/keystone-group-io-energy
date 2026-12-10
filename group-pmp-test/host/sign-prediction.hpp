#ifndef KEYSTONE_SIGN_PREDICTION_HPP
#define KEYSTONE_SIGN_PREDICTION_HPP
#include "../signing/request-slo-dvfs.h"
#include "sign-sync-model.hpp"
#include <cstdio>
#include <ctime>
#include <iomanip>
#include <sstream>
#include <string>

static std::string sign_sequence_id(uint64_t requests,uint64_t interval,uint64_t burst,
                                    uint64_t bytes,const std::string& profile) {
  return "sign-input-v1:n="+std::to_string(requests)+":interval_us="+std::to_string(interval)+
      ":burst="+std::to_string(burst)+":bytes="+std::to_string(bytes)+":profile="+profile;
}

static std::string sign_csv_quote(const std::string& text) {
  std::string out="\"";
  for(char c:text) { if(c=='\"') out+='\"'; out+=c; }
  return out+'\"';
}

// Read-only forecast: no device, CPUFreq, enclave, or observation of completions.
static bool sign_write_prediction(const std::string& prefix,uint64_t requests,uint64_t interval,
                                  uint64_t burst,uint64_t bytes,unsigned workers,unsigned deadline,
                                  unsigned percentile,unsigned window,bool sync=false,
                                  const char* sync_path=nullptr,const std::string& profile="constant") {
  sign_slo_dvfs model;
  if(!model.configure(workers) || !model.settings(deadline,percentile,window)) return false;
  SignSyncModel sync_model;
  if(sync) {
    sync_model.load(sync_path);
    sync_model.apply(model,workers,bytes,burst,percentile,window,requests);
  }
  model.context(bytes,burst,sync ? 0 : 21);
  const double rate=interval ? 1e6*burst/interval : 0;
  const auto forecast=model.forecast(rate);
  struct timespec real={},mono={};
  if(clock_gettime(CLOCK_REALTIME,&real) || clock_gettime(CLOCK_MONOTONIC_RAW,&mono)) return false;
  const uint64_t real_ns=uint64_t(real.tv_sec)*1000000000+real.tv_nsec;
  const uint64_t mono_ns=uint64_t(mono.tv_sec)*1000000000+mono.tv_nsec;
  const double input_s=profile=="phase-200-1200-200" ? 39.95 : ((requests-1)/burst)*interval/1e6;
  const auto sequence=sign_sequence_id(requests,interval,burst,bytes,profile);
  std::ostringstream csv;
  csv<<std::setprecision(15)
     <<"snapshot_schema,round_id,input_sequence_id,realtime_ns,monotonic_raw_ns,model_revision,"
       "curve_sha256,capacity_sha256,workers,reference_workers,requests,reference_requests,"
       "energy_comparable,arrival_rps,interval_us,burst,input_bytes,percentile,deadline_ms,window_ms,"
       "khz,capacity_rps,curve_status,curve_method,anchor_low_rps,anchor_high_rps,predicted_quantile_ms,"
       "reference_power_mW,reference_duration_s,predicted_energy_J,input_duration_s,"
       "input_plus_predicted_quantile_s,feasible,feasible_mask,selected_khz,selection_reason,"
       "predicted_slo_feasible,guarantee,model_scope,reference_reserves_per_lane,selection_uses_feedback\n";
  for(unsigned f=0;f<4;++f) {
    const auto& e=forecast.estimates[f];
    const bool known=e.status==SignCurves::supported;
    csv<<"sign-preplay-forecast-v1,"<<sign_csv_quote(prefix)<<','<<sign_csv_quote(sequence)<<','
       <<real_ns<<','<<mono_ns<<','<<sign_slo_dvfs::revision()<<','
       <<(sync ? sync_model.source_sha256 : SignCurvePriors::source_sha256)
       <<','<<(sync ? sync_model.source_sha256 : EnergyPriors::source_sha256)<<','<<workers<<",3,"<<requests<<','<<model.curve_table().reference_requests
       <<','<<(profile=="constant" && requests==model.curve_table().reference_requests)<<','<<rate<<','<<interval<<','<<burst
       <<','<<bytes<<','<<percentile<<','<<deadline<<','<<window<<','<<model.khz[f]<<','<<model.capacity[f]
       <<','<<e.status<<','<<e.method<<','<<e.anchor_low_rps<<','<<e.anchor_high_rps
       <<','<<(known?e.latency_ms:-1)<<','<<(known?e.power_mw:-1)<<','<<(known?e.duration_s:-1)
       <<','<<(known?forecast.energy_mj[f]/1000:-1)<<','<<input_s
       <<','<<(known?input_s+e.latency_ms/1000:-1)<<','<<((forecast.feasible>>f)&1)
       <<','<<forecast.feasible<<','<<model.khz[forecast.selected]<<','<<forecast.reason
       <<','<<(forecast.feasible!=0)<<",0,"<<(sync ? "sync-k0-fixed-opp-reference" : "async-fixed-opp-reference")
       <<','<<(sync ? 0 : 1)<<",0\n";
  }
  const std::string path=prefix+"-preplay-d"+std::to_string(deadline)+"ms.csv";
  FILE* out=std::fopen(path.c_str(),"wx");
  if(!out) return false;
  const auto data=csv.str();
  const bool written=std::fwrite(data.data(),1,data.size(),out)==data.size();
  const bool closed=std::fclose(out)==0;
  return written && closed;
}
#endif
