#ifndef KEYSTONE_SIGN_REQUEST_SLO_DVFS_H
#define KEYSTONE_SIGN_REQUEST_SLO_DVFS_H
#include "request-dvfs.h"
#include "measured-sign-curves.h"

// Count each deadline once, including expired requests with no response.
struct SignDeadlineCohorts {
  uint64_t deadline_ns=UINT64_C(100000000);
  uint64_t cursor=0, oldest=0, due=0, late=0, oldest_age_ns=0;
  template<class Arrival,class Receipt>
  void advance(uint64_t now,uint64_t released,Arrival arrival,Receipt receipt) {
    while (cursor<released && now>=arrival(cursor)+deadline_ns) {
      const uint64_t c=receipt(cursor), d=arrival(cursor)+deadline_ns;
      ++due;
      if (!c || c>d) ++late;
      ++cursor;
    }
    while (oldest<released && receipt(oldest)) ++oldest;
    oldest_age_ns=oldest<released ? now-arrival(oldest) : 0;
  }
  static bool met(uint64_t on_time,uint64_t total,unsigned percentile=95) {
    return total && percentile>0 && percentile<=100 &&
           on_time>=(total/100)*percentile+((total%100)*percentile+99)/100;
  }
};

// Estimate rate over complete observed arrival intervals, not polling edges.
// The caller supplies only released timestamps; no future schedule is queried.
struct SignArrivalIntervals {
  uint64_t first_ns=0,first_count=0,last_ns=0,last_count=0;
  uint64_t anchor_ns=0,anchor_count=0,span_ns=0,span_count=0;
  bool seen=false,anchored=false;
  bool observe(uint64_t ns,uint64_t cumulative) {
    if (!cumulative || (seen && (ns<last_ns || cumulative<=last_count))) return false;
    if (!seen) { first_ns=ns; seen=true; }
    if (ns==first_ns) first_count=cumulative;
    last_ns=ns; last_count=cumulative;
    return true;
  }
  bool sample(uint64_t now,uint64_t arrived,double& rate) {
    span_ns=span_count=0;
    if (!seen || now<last_ns || arrived!=last_count) return false;
    const uint64_t base_ns=anchored ? anchor_ns : first_ns;
    const uint64_t base_count=anchored ? anchor_count : first_count;
    if (last_ns<=base_ns || last_count<=base_count) return false;
    span_ns=last_ns-base_ns; span_count=last_count-base_count;
    rate=span_count*1e9/span_ns;
    anchored=true; anchor_ns=last_ns; anchor_count=last_count;
    return true;
  }
};

// Frozen response curves and Pbar*T ranking, with measured-range interpolation
// and confirmation of energy-only changes. Deadline protection is immediate.
// The base provides legacy OPP/topology storage only; no online learning is used.
struct sign_slo_dvfs : sign_energy_dvfs {
  static const char* revision() { return "sign-v2-interpolation-only-20261211"; }
  enum { reference_reserves=21 };
  enum SloReason { energy_hold=0, energy_change=1, no_due_hold=2,
                  violation_hold=3, deadline_raise=4, predicted_infeasible=5,
                  drain_hold=6, idle_hold=7, calibration_missing=8,
                  calibration_out_of_range=9, calibration_context=10,
                  energy_confirm=11, calibration_regime_gap=12, capacity_saturated=13,
                  startup_model=14, startup_no_rate=15 };
  struct Forecast {
    SignCurves::Estimate estimates[count];
    double energy_mj[count];
    unsigned feasible=0,supported=0,extrapolated=0,selected=3,reason=startup_model;
  };
  unsigned startup_reason=startup_no_rate,startup_feasible_mask=0;
  double startup_rate=0;
  bool initialized=false;
  bool sync_reference=false;
  unsigned window_ms=200, percentile=95;
  uint64_t deadline_ns=UINT64_C(100000000), due_window=0, late_window=0, window_ns=0;
  double completion_rps=0, late_ratio=-1, oldest_ms=0;
  double latency_ms[count]={}, power_mw[count]={}, duration_s[count]={};
  unsigned curve_status[count]={}, curve_runs[count]={};
  unsigned curve_method[count]={},extrapolated_mask=0;
  double anchor_low_rps[count]={},anchor_high_rps[count]={};
  unsigned feasible_mask=0,supported_mask=0,slo_reason=energy_hold;
  uint64_t infeasible_decisions=0,insufficient_decisions=0,out_of_range_decisions=0;
  bool feedback_valid=false,warning=false;
  SignArrivalIntervals arrivals;
  double raw_arrival_rps=0;
  bool arrival_span_used=false;
  unsigned energy_candidate=count,energy_confirm_count=0;
  static const unsigned energy_confirm_windows=2;
  uint64_t regime_gap_decisions=0;
  uint64_t extrapolated_decisions=0,selected_extrapolated_decisions=0,capacity_saturated_decisions=0;
  sign_slo_dvfs() { opp=candidate=low=high=fastest(15); next_ns=window_ms*UINT64_C(1000000); }
  bool settings(unsigned d,unsigned p,unsigned w) {
    if (initialized || last_decision || !d || d>60000 || !p || p>100 || w<20 || w>5000) return false;
    deadline_ns=d*UINT64_C(1000000); percentile=p; window_ms=w;
    next_ns=w*UINT64_C(1000000); return true;
  }
  void context(unsigned bytes,unsigned burst,unsigned reserves) {
    input_bytes=bytes; request_burst=burst; reserve_signature=reserves;
  }
  bool reference_topology_matched() const {
    return workers==3 && lanes==3 && max_per_lane==1 &&
           reserve_signature==(sync_reference ? 0u : static_cast<unsigned>(reference_reserves));
  }
  void curve_table(const SignCurves::Table& value) { table=value; }
  bool placeholder_curves=false;
  const SignCurves::Table& curve_table() const { return table; }
  unsigned fastest(unsigned mask) const {
    unsigned best=count;
    for (unsigned f=0;f<count;++f) if (mask&(1u<<f))
      if (best==count || capacity[f]>capacity[best] ||
          (capacity[f]==capacity[best] && (f==opp || (best!=opp && f<best)))) best=f;
    return best==count ? opp : best;
  }
  Forecast forecast(double rate) const {
    Forecast out;
    out.selected=fastest(15);
    for(unsigned f=0;f<count;++f) {
      out.energy_mj[f]=-1;
      auto& e=out.estimates[f];
      e=table.lookup(f,rate,input_bytes,request_burst,percentile,window_ms,capacity[f],placeholder_curves);
      if(e.status!=SignCurves::supported) continue;
      out.supported|=1u<<f;
      if(e.method==SignCurves::extrapolated_low || e.method==SignCurves::extrapolated_high)
        out.extrapolated|=1u<<f;
      out.energy_mj[f]=e.power_mw*e.duration_s;
      if(rate<capacity[f] && e.latency_ms<=deadline_ns/1e6) out.feasible|=1u<<f;
    }
    if (!(rate>0) || !std::isfinite(rate)) out.reason=startup_no_rate;
    else if(rate>=capacity[fastest(15)]) out.reason=capacity_saturated;
    else if(out.feasible) {
      unsigned best=count;
      for(unsigned f=0;f<count;++f) if(out.feasible&(1u<<f))
        if(best==count || out.energy_mj[f]<out.energy_mj[best]) best=f;
      out.selected=best;
    } else {
      out.reason=predicted_infeasible;
      for(const auto& e:out.estimates)
        if(e.status!=SignCurves::supported && e.status!=SignCurves::capacity_exceeded)
          out.reason=calibration_missing;
      for(const auto& e:out.estimates)
        if(e.status==SignCurves::outside_range) out.reason=calibration_out_of_range;
      for(const auto& e:out.estimates)
        if(e.status==SignCurves::context_mismatch) out.reason=calibration_context;
    }
    return out;
  }
  bool initialize(double planned_rate) {
    if(initialized || last_decision) return false;
    const auto f=forecast(planned_rate);
    startup_rate=planned_rate; startup_reason=f.reason; startup_feasible_mask=f.feasible;
    opp=candidate=low=high=f.selected; initialized=true;
    return true;
  }
  void decide(uint64_t now,uint64_t arrived,uint64_t completed,uint64_t admitted,
              const SignDeadlineCohorts& cohort) {
    if (now<next_ns || now<=last_decision || arrived<last_arrived || completed<last_completed ||
        completed>admitted || admitted>arrived || cohort.due<feedback_due || cohort.late<feedback_late)
      return;
    window_ns=now-last_decision;
    const uint64_t pending=arrived-completed;
    queue_delta=static_cast<double>(pending)-last_pending;
    raw_arrival_rps=(arrived-last_arrived)*1e9/window_ns;
    arrival_rps=raw_arrival_rps;
    arrival_span_used=arrivals.sample(now,arrived,arrival_rps);
    completion_rps=(completed-last_completed)*1e9/window_ns;
    quiet=arrived==last_arrived && !pending;
    oldest_ms=cohort.oldest_age_ns/1e6;
    due_window=cohort.due-feedback_due; late_window=cohort.late-feedback_late;
    feedback_valid=due_window!=0;
    late_ratio=feedback_valid ? static_cast<double>(late_window)/due_window : -1;
    warning=feedback_valid && late_window>0 &&
            late_window*100>=due_window*(100-percentile);
    feasible_mask=supported_mask=extrapolated_mask=0;
    for (unsigned f=0;f<count;++f) {
      latency_ms[f]=power_mw[f]=duration_s[f]=score_mj[f]=-1;
      curve_runs[f]=0; curve_status[f]=SignCurves::missing;
      curve_method[f]=SignCurves::unavailable; anchor_low_rps[f]=anchor_high_rps[f]=0;
    }
    unsigned chosen=opp;
    // Order matters: no idle downshift or drain optimization beyond the paper.
    if (input_closed) slo_reason=drain_hold;
    else if (quiet) slo_reason=idle_hold;
    else {
      const auto prediction=forecast(arrival_rps);
      for (unsigned f=0;f<count;++f) {
        const auto& e=prediction.estimates[f];
        curve_status[f]=e.status;
        if (e.status!=SignCurves::supported) continue;
        supported_mask|=1u<<f;
        curve_method[f]=e.method; anchor_low_rps[f]=e.anchor_low_rps; anchor_high_rps[f]=e.anchor_high_rps;
        if (e.method==SignCurves::extrapolated_low || e.method==SignCurves::extrapolated_high)
          extrapolated_mask|=1u<<f;
        latency_ms[f]=e.latency_ms; power_mw[f]=e.power_mw;
        duration_s[f]=e.duration_s; curve_runs[f]=e.runs;
        score_mj[f]=e.power_mw*e.duration_s;
        if (arrival_rps<capacity[f] && e.latency_ms<=deadline_ns/1e6) feasible_mask|=1u<<f;
      }
      // Unknown candidates are excluded, not permission to discard another
      // independently supported feasible OPP or invent a missing curve point.
      if (arrival_rps>=capacity[fastest(15)]) {
        chosen=fastest(15); slo_reason=capacity_saturated;
        ++capacity_saturated_decisions; ++infeasible_decisions;
      } else if (!feasible_mask && supported_mask!=15) {
        chosen=fastest(15); ++insufficient_decisions;
        slo_reason=calibration_missing;
        for (unsigned f=0;f<count;++f)
          if (curve_status[f]==SignCurves::outside_range) slo_reason=calibration_out_of_range;
        if (slo_reason==calibration_out_of_range) ++out_of_range_decisions;
        for (unsigned f=0;f<count;++f)
          if (curve_status[f]==SignCurves::context_mismatch) slo_reason=calibration_context;
        if (slo_reason==calibration_missing) {
          bool gap=false,unknown=false;
          for (unsigned f=0;f<count;++f) {
            gap=gap || curve_status[f]==SignCurves::unstable_bracket;
            unknown=unknown || (curve_status[f]!=SignCurves::supported &&
                               curve_status[f]!=SignCurves::capacity_exceeded);
          }
          if (gap) { slo_reason=calibration_regime_gap; ++regime_gap_decisions; }
          else if (!unknown) {
            slo_reason=predicted_infeasible; ++infeasible_decisions; --insufficient_decisions;
          }
        }
      } else if (!feasible_mask) {
        chosen=fastest(15); slo_reason=predicted_infeasible; ++infeasible_decisions;
      } else if (!feedback_valid || warning) {
        if (warning && pending && queue_delta>=0) {
          chosen=fastest(feasible_mask); slo_reason=deadline_raise;
        } else {
          chosen=(feasible_mask&(1u<<opp)) ? opp : fastest(feasible_mask);
          slo_reason=feedback_valid ? violation_hold : no_due_hold;
        }
      } else {
        chosen=count;
        for (unsigned f=0;f<count;++f) if (feasible_mask&(1u<<f))
          if (chosen==count || score_mj[f]<score_mj[chosen] ||
              (score_mj[f]==score_mj[chosen] && (f==opp || (chosen!=opp && f<chosen)))) chosen=f;
        slo_reason=chosen==opp ? energy_hold : energy_change;
        if (chosen!=opp && (feasible_mask&(1u<<opp))) {
          if (energy_candidate!=chosen) { energy_candidate=chosen; energy_confirm_count=0; }
          ++energy_confirm_count;
          if (energy_confirm_count<energy_confirm_windows) {
            chosen=opp; slo_reason=energy_confirm;
          }
        }
      }
    }
    if (slo_reason!=energy_confirm) { energy_candidate=count; energy_confirm_count=0; }
    if (extrapolated_mask) ++extrapolated_decisions;
    if (extrapolated_mask&(1u<<chosen)) ++selected_extrapolated_decisions;
    candidate=low=high=chosen; plan_mj=score_mj[chosen];
    gain_mj=score_mj[opp]>=0 && plan_mj>=0 ? score_mj[opp]-plan_mj : 0;
    reason=chosen==opp ? hold : change;
    if (chosen!=opp) { opp=chosen; applied(now); }
    last_decision=now; last_arrived=arrived; last_completed=completed; last_pending=pending;
    feedback_due=cohort.due; feedback_late=cohort.late;
    next_ns=now+window_ms*UINT64_C(1000000);
  }
private:
  uint64_t last_decision=0,last_arrived=0,last_completed=0,last_pending=0;
  uint64_t feedback_due=0,feedback_late=0;
  unsigned input_bytes=256,request_burst=10,reserve_signature=21;
  SignCurves::Table table=SignCurvePriors::table;
};
#endif
