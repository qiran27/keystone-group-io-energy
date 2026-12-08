#ifndef KEYSTONE_SIGN_REQUEST_RISK_H
#define KEYSTONE_SIGN_REQUEST_RISK_H
#include <cstddef>
#include <cstdint>
#include <tuple>

namespace SignRisk {
enum { deadline_ms=100, window_ms=200, rate_width=100,
       min_samples=200, min_windows=10, min_runs=2, max_cells=4096 };
struct Key {
  unsigned workers, bytes, burst, reserves, opp, closed, rate, queue;
  bool operator<(const Key& b) const {
    return std::tie(workers,bytes,burst,reserves,opp,closed,rate,queue)<
           std::tie(b.workers,b.bytes,b.burst,b.reserves,b.opp,b.closed,b.rate,b.queue);
  }
};
struct Cell { Key key; uint64_t samples, late; unsigned windows, runs; };
inline unsigned rate_bin(double rate) {
  if (!(rate>0)) return 0;
  // Centre positive-rate bins on multiples of 100 to tolerate sample jitter.
  return 1+static_cast<unsigned>(rate/rate_width+0.5);
}
inline unsigned queue_bin(uint64_t q) {
  unsigned bin=0;
  while (q) { ++bin; q>>=1; }
  return bin; // 0, 1, 2..3, 4..7, ...; no extrapolation between bins.
}
struct Estimate {
  uint64_t samples=0, late=0;
  unsigned windows=0, runs=0;
  bool supported=false;
  double probability() const { return samples ? static_cast<double>(late)/samples : -1; }
  bool feasible() const { return supported && late<=samples/20; }
};
class Table {
  const Cell* cells;
  size_t count;
public:
  Table(const Cell* data,size_t n):cells(data),count(n) {}
  Estimate lookup(const Key& key) const {
    size_t lo=0,hi=count;
    while (lo<hi) {
      const size_t mid=lo+(hi-lo)/2;
      if (cells[mid].key<key) lo=mid+1; else hi=mid;
    }
    Estimate e;
    if (lo==count || key<cells[lo].key) return e;
    const Cell& c=cells[lo];
    e.samples=c.samples; e.late=c.late; e.windows=c.windows; e.runs=c.runs;
    e.supported=c.late<=c.samples && c.samples>=min_samples &&
                c.windows>=min_windows && c.runs>=min_runs;
    return e;
  }
};
}
#endif
