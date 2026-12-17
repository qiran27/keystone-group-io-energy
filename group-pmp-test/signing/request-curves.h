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
              extrapolated_low=3, extrapolated_high=4, illustrative_point=5, illustrative_interpolation=6 };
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
                  double capacity=0,bool allow_placeholder=false) const {
    Estimate out;
    if (b!=bytes || batch!=burst || p!=percentile || w!=window_ms) {
      out.status=context_mismatch; return out;
    }
    if (!(rate>0) || !std::isfinite(rate)) { out.status=outside_range; return out; }
    if (capacity>0 && rate>=capacity) { out.status=capacity_exceeded; return out; }
    const Point *lo=nullptr,*hi=nullptr;
    const Point* rounded=nullptr;
    const double interval_us=std::floor(1e6*batch/rate+.5);
    for (size_t i=0;i<count;++i) {
      const Point& x=points[i];
      if (x.opp!=opp || (x.runs<3 && !(allow_placeholder && x.runs==0)) || !(x.rate>0) || !(x.latency_ms>=0) ||
          !(x.power_mw>0) || !(x.duration_s>0) || !std::isfinite(x.rate) ||
          !std::isfinite(x.latency_ms) || !std::isfinite(x.power_mw) ||
          !std::isfinite(x.duration_s)) continue;
      // Overloaded finite-batch quantiles must not anchor a stable-rate curve.
      if (capacity>0 && x.rate>=capacity) continue;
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
      // New measured network coverage replaces endpoint trend extrapolation.
      out.status=outside_range; return out;
    }
    const double t=lo==hi ? 0 : (rate-lo->rate)/(hi->rate-lo->rate);
    out.status=supported;
    out.latency_ms=lo->latency_ms+t*(hi->latency_ms-lo->latency_ms);
    out.power_mw=lo->power_mw+t*(hi->power_mw-lo->power_mw);
    out.duration_s=lo->duration_s+t*(hi->duration_s-lo->duration_s);
    if (!(out.latency_ms>=0) || !(out.power_mw>0) || !(out.duration_s>0) ||
        !std::isfinite(out.latency_ms) || !std::isfinite(out.power_mw) ||
        !std::isfinite(out.duration_s)) { out.status=invalid_trend; return out; }
    out.method=method; out.anchor_low_rps=lo->rate; out.anchor_high_rps=hi->rate;
    out.runs=lo->runs<hi->runs ? lo->runs : hi->runs;
    if(allow_placeholder && !out.runs) out.method=lo==hi ? illustrative_point : illustrative_interpolation;
    return out;
  }
};
}
#endif
