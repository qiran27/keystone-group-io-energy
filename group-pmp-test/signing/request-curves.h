#ifndef KEYSTONE_SIGN_REQUEST_CURVES_H
#define KEYSTONE_SIGN_REQUEST_CURVES_H
#include <stddef.h>
#include <stdint.h>
#include <cmath>

namespace SignCurves {
struct Point {
  unsigned opp;
  double rate, latency_ms, power_mw, duration_s;
  unsigned runs;
};
enum Status { supported=0, missing=1, outside_range=2, context_mismatch=3,
              unstable_bracket=4, capacity_exceeded=5,
              insufficient_trend=6, invalid_trend=7 };
enum Method { unavailable=0, measured=1, interpolated=2,
              extrapolated_low=3, extrapolated_high=4 };
struct Estimate {
  Status status=missing;
  Method method=unavailable;
  double latency_ms=-1, power_mw=-1, duration_s=-1;
  double anchor_low_rps=0, anchor_high_rps=0;
  unsigned runs=0;
};
struct Table {
  const Point* points;
  size_t count;
  unsigned bytes, burst, percentile, window_ms;
  uint64_t reference_requests;
  double input_seconds(double rate) const {
    if (!burst || !reference_requests || !(rate>0)) return -1;
    const double period_us=std::floor(1e6*burst/rate+.5);
    return period_us>=1 ? ((reference_requests-1)/burst)*period_us/1e6 : -1;
  }
  Estimate lookup(unsigned opp,double rate,unsigned b,unsigned batch,unsigned p,unsigned w,
                  double capacity=0) const {
    Estimate out;
    if (b!=bytes || batch!=burst || p!=percentile || w!=window_ms) {
      out.status=context_mismatch; return out;
    }
    if (!(rate>0) || !std::isfinite(rate)) { out.status=outside_range; return out; }
    if (capacity>0 && rate>=capacity) { out.status=capacity_exceeded; return out; }
    const Point *lo=nullptr,*hi=nullptr,*first=nullptr,*second=nullptr;
    const Point *last=nullptr,*penultimate=nullptr;
    const Point* rounded=nullptr;
    const double interval_us=std::floor(1e6*batch/rate+.5);
    for (size_t i=0;i<count;++i) {
      const Point& x=points[i];
      if (x.opp!=opp || x.runs<3 || !(x.rate>0) || !(x.latency_ms>=0) ||
          !(x.power_mw>0) || !(x.duration_s>0) || !std::isfinite(x.rate) ||
          !std::isfinite(x.latency_ms) || !std::isfinite(x.power_mw) ||
          !std::isfinite(x.duration_s)) continue;
      // Overloaded finite-batch quantiles must not anchor a stable-rate curve.
      if (capacity>0 && x.rate>=capacity) continue;
      if (!first || x.rate<first->rate) { second=first; first=&x; }
      else if (x.rate>first->rate && (!second || x.rate<second->rate)) second=&x;
      if (!last || x.rate>last->rate) { penultimate=last; last=&x; }
      else if (x.rate<last->rate && (!penultimate || x.rate>penultimate->rate)) penultimate=&x;
      // Training labels use nominal rates, but the generator rounds burst
      // intervals to whole microseconds. Match only the identical interval.
      if (batch && interval_us>=1 && interval_us==std::floor(1e6*batch/x.rate+.5) &&
          (!rounded || std::fabs(x.rate-rate)<std::fabs(rounded->rate-rate))) rounded=&x;
      if (x.rate<=rate && (!lo || x.rate>lo->rate)) lo=&x;
      if (x.rate>=rate && (!hi || x.rate<hi->rate)) hi=&x;
    }
    if (rounded) { lo=hi=rounded; rate=rounded->rate; }
    if (!lo && !hi) return out;
    Method method=lo==hi ? measured : interpolated;
    if (!lo || !hi) {
      // Extrapolation needs a capacity bound and two distinct stable anchors.
      if (!(capacity>0) || !std::isfinite(capacity)) { out.status=outside_range; return out; }
      if (!lo) { lo=first; hi=second; method=extrapolated_low; }
      else { lo=penultimate; hi=last; method=extrapolated_high; }
      if (!lo || !hi) { out.status=insufficient_trend; return out; }
    }
    const double t=lo==hi ? 0 : (rate-lo->rate)/(hi->rate-lo->rate);
    out.status=supported;
    out.latency_ms=lo->latency_ms+t*(hi->latency_ms-lo->latency_ms);
    out.power_mw=lo->power_mw+t*(hi->power_mw-lo->power_mw);
    out.duration_s=lo->duration_s+t*(hi->duration_s-lo->duration_s);
    if (method==extrapolated_low || method==extrapolated_high) {
      const Point* edge=method==extrapolated_low ? lo : hi;
      const double delta=rate-edge->rate, width=hi->rate-lo->rate;
      // Noisy downward secants must not predict falling delay or power as load rises.
      const double r_slope=std::fmax(0.0,(hi->latency_ms-lo->latency_ms)/width);
      const double p_slope=std::fmax(0.0,(hi->power_mw-lo->power_mw)/width);
      out.latency_ms=std::fmax(0.0,edge->latency_ms+delta*r_slope);
      out.power_mw=edge->power_mw+delta*p_slope;
      const double input=input_seconds(rate), a=input_seconds(lo->rate), b=input_seconds(hi->rate);
      if (input<0 || a<0 || b<0) { out.status=invalid_trend; return out; }
      // Total duration is not linear in arrival rate: preserve N/rate input time
      // and extrapolate only the nonnegative final-drain residual.
      const double tail_a=std::fmax(0.0,lo->duration_s-a);
      const double tail_b=std::fmax(0.0,hi->duration_s-b);
      out.duration_s=input+std::fmax(0.0,tail_a+t*(tail_b-tail_a));
    }
    if (!(out.latency_ms>=0) || !(out.power_mw>0) || !(out.duration_s>0) ||
        !std::isfinite(out.latency_ms) || !std::isfinite(out.power_mw) ||
        !std::isfinite(out.duration_s)) { out.status=invalid_trend; return out; }
    out.method=method; out.anchor_low_rps=lo->rate; out.anchor_high_rps=hi->rate;
    out.runs=lo->runs<hi->runs ? lo->runs : hi->runs;
    return out;
  }
};
}
#endif
