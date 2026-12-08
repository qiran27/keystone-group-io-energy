#ifndef KEYSTONE_SIGN_REQUEST_DVFS_H
#define KEYSTONE_SIGN_REQUEST_DVFS_H
#include <stdint.h>
#include "measured-energy-priors.h"

struct sign_energy_dvfs {
  enum { count=4, period_ms=200, dwell_ms=400, settle_ms=20,
         learn_ms=60, quiet_ms=600, reference_workers=3, reference_lanes=3 };
  enum Reason { hold, residency, confirm_down, margin, change, idle };
  const unsigned khz[count]={375000,500000,750000,1500000};
  // Calibrated whole-board priors; power is not learned from CPU utilization.
  double busy_mw[count]={}, idle_mw[count]={};
  double prior[count]={}, capacity[count]={};
  uint64_t learned[count]={};
  const double switch_mj=8, margin_mj=25;
  unsigned opp=2, candidate=2;
  unsigned low=2, high=2;
  double plan_mj=0, enter_queue=0, exit_queue=0, queue_delta=0;
  Reason reason=hold;
  double arrival_rps=0, score_mj[count]={}, gain_mj=0;
  bool quiet=false;
  bool input_closed=false, admission_limited=false, service_model_valid=false;
  double control_fraction=0;
  uint64_t next_ns=UINT64_C(200000000), changed_ns=0;
  unsigned workers=3, lanes=3, max_per_lane=1, queue_floor=12;
  unsigned learn_window_ms=60, learn_limit_ms=250;
  sign_energy_dvfs() { configure(3); }
  bool configure(unsigned n) {
    if (!n || n>9 || seen_ns) return false;
    workers=n; lanes=n<3 ? n : 3; max_per_lane=(n+2)/3;
    queue_floor=4*n;
    learn_window_ms=learn_ms*max_per_lane;
    learn_limit_ms=learn_window_ms*2>250 ? learn_window_ms*2 : 250;
    for (unsigned i=0;i<count;++i) {
      // One three-lane/single-Worker reference for every runtime topology.
      // Only admitted-service observations can adapt capacity; no Worker scaling.
      capacity[i]=prior[i]=EnergyPriors::sign_capacity[i];
      busy_mw[i]=EnergyPriors::sign_busy_mw[i];
      idle_mw[i]=EnergyPriors::sign_idle_mw[i];
    }
    return true;
  }

  // Existing result deliveries provide short, continuously queued samples.
  // Windows never span frequency transitions or queue-empty observations.
  void observe(uint64_t now,uint64_t arrived,uint64_t completed,
               uint64_t admitted=UINT64_MAX) {
    if (admitted==UINT64_MAX) admitted=arrived;
    if (now<seen_ns || arrived<seen_in || completed<seen_out ||
        completed>admitted || admitted>arrived)
      return;
    if (arrived!=seen_in) last_input_ns=now;
    seen_ns=now; seen_in=arrived; seen_out=completed;
    admission_limited=arrived-completed>=queue_floor && admitted-completed<lanes;
    if (now<changed_ns+settle_ms*UINT64_C(1000000) ||
        arrived-completed<queue_floor || admission_limited) { learning=false; return; }
    if (!learning) { begin(now,completed); return; }
    uint64_t elapsed=now-window_ns;
    if (elapsed<learn_window_ms*UINT64_C(1000000)) return;
    uint64_t finished=completed-window_out;
    double rate=finished*1e9/elapsed;
    if (elapsed<=learn_limit_ms*UINT64_C(1000000) && finished>=(lanes==3 ? 24u : 6u*lanes) &&
        rate>=prior[opp]*(max_per_lane>1 ? 0.125 : 0.5) && rate<=prior[opp]*2) {
      double weight=learned[opp] ? 0.15 : 0.5;
      capacity[opp]=(1-weight)*capacity[opp]+weight*rate;
      ++learned[opp];
      fit_service_cost();
    }
    begin(now,completed);
  }
  void applied(uint64_t now) { changed_ns=now; learning=false; }

  void close_input() { input_closed=true; }

  void sample(uint64_t now,uint64_t arrived,uint64_t completed,
              uint64_t admitted=UINT64_MAX) {
    if (now<next_ns || arrived<last_in || completed<last_out || completed>arrived) return;
    if (admitted!=UINT64_MAX && (admitted>arrived || completed>admitted)) return;
    observe(now,arrived,completed,admitted);
    const double dt=(now-last_ns)*1e-9;
    const uint64_t pending=arrived-completed;
    queue_delta=static_cast<double>(pending)-last_pending;
    const double rate=(arrived-last_in)/dt;
    arrival_rps=last_ns ? 0.5*(arrival_rps+rate) : rate;
    quiet=now>=last_input_ns+quiet_ms*UINT64_C(1000000);
    const double dwell=dwell_ms/1000.0;
    // Constant-OPP one-second energy, including the same OPP's extra drain
    // time when arrivals exceed capacity. No hypothetical future rescue.
    unsigned single=opp;
    for (unsigned f=0;f<count;++f) {
      if (quiet || input_closed) {
        score_mj[f]=(pending ? pending*busy_mw[f]/capacity[f] : idle_mw[f]*dwell)
                    +(f==opp ? 0 : switch_mj);
      } else {
        double use=arrival_rps/capacity[f];
        score_mj[f]=use>=1 ? busy_mw[f]*use
                          : idle_mw[f]+(busy_mw[f]-idle_mw[f])*use;
      }
    }
    for (unsigned f=0;f<count;++f)
      if (score_mj[f]<score_mj[single]) single=f;
    candidate=low=high=single;
    plan_mj=score_mj[single]; enter_queue=exit_queue=0;
    if (!quiet && !input_closed) {
      // At most three adjacent pairs; a pair must bracket observed arrivals.
      for (unsigned f=0;f+1<count;++f) {
        if (!(capacity[f]<arrival_rps && arrival_rps<capacity[f+1])) continue;
        double fraction=(arrival_rps-capacity[f])/(capacity[f+1]-capacity[f]);
        double shorter=fraction<1-fraction ? fraction : 1-fraction;
        double cycle=dwell/shorter;
        double power=(1-fraction)*busy_mw[f]+fraction*busy_mw[f+1]+2*switch_mj/cycle;
        if (power+margin_mj<plan_mj) { low=f; high=f+1; plan_mj=power; }
      }
      if (low!=high) {
        // Do not spend another decision interval at high OPP to clear a
        // shrinking pipeline tail. Accumulate a full high residency's net
        // work above this exit band before returning high.
        const double surplus=capacity[high]-arrival_rps;
        exit_queue=queue_floor+surplus*period_ms/1000.0;
        enter_queue=exit_queue+surplus*dwell;
        const bool release=pending<=queue_floor ||
                           (pending<=exit_queue && queue_delta<=0);
        candidate=pending>=enter_queue ? high :
                  release ? low : (opp==high ? high : low);
      }
    }
    gain_mj=score_mj[opp]-score_mj[candidate];
    if (low!=high) gain_mj=score_mj[opp]-plan_mj;
    reason=hold;
    if (candidate==opp) down_count=0;
    else if (now<changed_ns+dwell_ms*UINT64_C(1000000)) {
      reason=residency; down_count=0;
    } else if (gain_mj<margin_mj) {
      reason=margin; down_count=0;
    } else if ((quiet || input_closed) && !pending) reason=idle;
    else if (candidate<opp && !input_closed && !(low!=high && opp==high && candidate==low)) {
      down_count=down_candidate==candidate ? down_count+1 : 1;
      down_candidate=candidate;
      reason=down_count>=2 ? change : confirm_down;
    } else reason=change;
    if (reason==change || reason==idle) {
      opp=candidate; down_count=0; applied(now);
    }
    last_ns=now; last_in=arrived; last_out=completed; last_pending=pending;
    next_ns=now+period_ms*UINT64_C(1000000);
  }
 private:
  uint64_t last_ns=0,last_in=0,last_out=0,last_pending=0;
  uint64_t last_input_ns=0,seen_ns=0,seen_in=0,seen_out=0;
  uint64_t window_ns=0,window_out=0;
  unsigned down_candidate=2,down_count=0;
  bool learning=false;
  // Fit completed-service time t(f)=a/f+b from two learned OPPs. Only
  // unmeasured OPP estimates change. b includes control/scheduling costs;
  // it is an empirical aggregate, not a measurement of CPU idle time.
  void fit_service_cost() {
    unsigned lo=count, hi=count;
    for (unsigned f=0;f<count;++f) if (learned[f]>=2) {
      if (lo==count) lo=f;
      hi=f;
    }
    if (lo==count || lo==hi) return;
    const double a=(1/capacity[lo]-1/capacity[hi])/(1.0/khz[lo]-1.0/khz[hi]);
    const double b=1/capacity[hi]-a/khz[hi];
    if (!(a>=0 && b>=0)) { service_model_valid=false; return; }
    service_model_valid=true;
    control_fraction=b/(a/khz[opp]+b);
    for (unsigned f=0;f<count;++f) if (!learned[f]) {
      const double predicted=1/(a/khz[f]+b);
      if (predicted>=prior[f]*0.125 && predicted<=prior[f]*2)
        capacity[f]=predicted;
    }
  }
  void begin(uint64_t now,uint64_t completed) {
    window_ns=now; window_out=completed; learning=true;
  }
};
#endif
