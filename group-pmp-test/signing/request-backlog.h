#ifndef KEYSTONE_SIGN_REQUEST_BACKLOG_H
#define KEYSTONE_SIGN_REQUEST_BACKLOG_H
#include <cmath>
#include <stdint.h>

// Actuator overlay for local W3 signing. Never add the temporary low OPP to
// the model's feasible mask or feed its predicted cost back into the model.
struct SignBacklog {
  enum { low=750000, high=1500000, period_ms=200 };
  static const char* revision() { return "sign-backlog-grid-w200-c1-b50-20261216"; }
  static bool valid_beta(unsigned pct) {
    return pct==10 || pct==20 || pct==25 || pct==30 || pct==40 || pct==50;
  }
  static bool eligible_point(uint64_t interval_us,uint64_t d_ms,unsigned pct) {
    const bool paired_rate=interval_us==12500 || interval_us==10000;
    // 0 is the matched original, not another beta. Only D400 is a sweep.
    if (paired_rate && d_ms==400) return !pct || valid_beta(pct);
    if (pct && pct!=50) return false;
    if ((paired_rate && (d_ms==800 || d_ms==1000)) ||
        (interval_us==16667 && d_ms==50) || (interval_us==12500 && d_ms==200)) return true;
    // Extend only the frozen beta experiment. start() still requires a
    // measured forecast with 1500 MHz as the sole feasible OPP.
    if (pct!=50 || interval_us<5000 || interval_us>100000) return false;
    const uint64_t rate=(10000000+interval_us/2)/interval_us;
    return (rate%100==0 || rate==250) && (10000000+rate/2)/rate==interval_us &&
           (d_ms==50 || d_ms==100 || d_ms==200 || d_ms==400 || d_ms==800 || d_ms==1000);
  }
  struct Check {
    uint64_t ns,span,arrived,accepted,received,due,late,model_ns,applied_ns;
    unsigned model_khz,mask,model_reason,before,target,requested,actual,low_count;
    bool warning,model_warning,protected_high,closed;
    const char* reason;
    int write_rc;
  };
  bool active=false, protected_high=false;
  unsigned beta_pct=0; // Hundredths of beta; zero disables the overlay.
  unsigned up=0,down=0;
  uint64_t first_up_ns=0,first_down_ns=0,protection_ns=0,interval_us=0;

  bool start(unsigned current,unsigned forecast,unsigned feasible,
             double capacity_low,uint64_t deadline_ms,uint64_t interval) {
    interval_us=interval;
    if (!beta_pct || !eligible_point(interval,deadline_ms,beta_pct)) return false;
    // beta * mu_750 [requests/s] * D [seconds], rounded up once.
    up=static_cast<unsigned>(std::ceil(capacity_low*deadline_ms*beta_pct/100000.0));
    down=up/2;
    active=forecast==high && feasible==8 && (current==low || current==high);
    return active;
  }

  // One actuator decision per model window, with exactly the same due cohort.
  template<class Model>
  Check check(uint64_t now,uint64_t arrived,uint64_t accepted,uint64_t received,
              unsigned current,const Model& model) {
    Check x={};
    x.ns=x.model_ns=now; x.span=model.window_ns;
    x.arrived=arrived; x.accepted=accepted; x.received=received;
    x.due=model.due_window; x.late=model.late_window;
    x.warning=x.model_warning=model.warning;
    x.model_khz=model.khz[model.opp]; x.mask=model.feasible_mask; x.model_reason=model.slo_reason;
    x.before=x.target=current; x.closed=model.input_closed;
    const bool eligible=x.model_khz==high && x.mask==8 && model.arrival_rps>0 &&
                        std::floor(1e7/model.arrival_rps+0.5)==interval_us;
    const uint64_t pending=arrived-received;
    if (x.closed) {
      x.reason="drain-hold";
    } else if (!eligible || (current!=low && current!=high)) {
      x.target=x.model_khz; x.reason="model";
    } else {
      if (x.warning && !protected_high) {
        protected_high=true;
        protection_ns=now;
      }
      if (protected_high) {
        x.target=high; x.reason="protect";
      } else if (current==low && pending>=up) {
        x.target=high; x.reason="backlog-up";
      } else if (current==high && pending<=down) {
        x.low_count=1; x.target=low; x.reason="backlog-down";
      } else x.reason="hold";
    }
    x.protected_high=protected_high;
    return x;
  }
};
#endif
