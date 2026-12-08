#ifndef ENERGY_SYNC_MARKER_HPP
#define ENERGY_SYNC_MARKER_HPP
#include "benchmark-energy-window.hpp"
#include <sched.h>

namespace EnergySync {
static volatile std::sig_atomic_t cancelled = 0;
inline void cancel(int) { cancelled = 1; }

// No enclave, device access, or benchmark data is used by this marker.
inline int emit(const std::string& path, const std::string& position, int cpu,
                uint64_t unit_ns = UINT64_C(1000000000)) {
  if (position != "pre" && position != "post") return 2;
  cpu_set_t saved, selected;
  if (cpu < 0 || cpu >= CPU_SETSIZE || sched_getaffinity(0, sizeof(saved), &saved)) return 2;
  CPU_ZERO(&selected); CPU_SET(cpu, &selected);
  if (sched_setaffinity(0, sizeof(selected), &selected)) {
    std::cerr << "[energy-sync] cannot bind marker to CPU" << cpu << std::endl;
    return 1;
  }
  const bool exists = access(path.c_str(), F_OK) == 0;
  if ((position == "pre" && exists) || (position == "post" && !exists)) {
    sched_setaffinity(0, sizeof(saved), &saved);
    std::cerr << "[energy-sync] refusing duplicate pre marker or post without pre" << std::endl;
    return 2;
  }
  std::ofstream out(path, std::ios::app);
  if (!exists) out << "version,position,segment,load,cpu,start_raw_ns,end_raw_ns,start_unix_ns,end_unix_ns,start_clock_pair_ns,end_clock_pair_ns,status\n";
  out.flush();
  bool ok = bool(out);
  const unsigned durations[] = {2, 1, 2, 2, 2};
  const char* names[] = {"idle-before", "pulse-short", "idle-middle", "pulse-long", "idle-after"};
  cancelled = 0;
  auto old_int = std::signal(SIGINT, cancel);
  auto old_term = std::signal(SIGTERM, cancel);
  std::cout << "[energy-sync] keystone-energy-capture-v1 position=" << position
            << " cpu=" << cpu << " pattern=idle2-busy1-idle2-busy2-idle2 outside_measurement=1" << std::endl;
  volatile uint64_t state = 1;
  for (unsigned segment = 0; segment < 5 && ok; ++segment) {
    BenchmarkEnergy::Stamp begin, end;
    begin.capture();
    const uint64_t deadline = begin.raw + durations[segment]*unit_ns;
    const bool busy = segment == 1 || segment == 3;
    ok = begin.raw != 0;
    if (busy) {
      while (ok && !cancelled) {
        const uint64_t now = BenchmarkEnergy::Stamp::ns(CLOCK_MONOTONIC_RAW);
        if (!now) { ok = false; break; }
        if (now >= deadline) break;
        for (unsigned i = 0; i < 1024; ++i) state = state * UINT64_C(6364136223846793005) + 1;
      }
      ok = ok && !cancelled;
    } else if (ok) ok = BenchmarkEnergy::sleep_until(deadline, &cancelled);
    end.capture();
    ok = ok && end.raw >= deadline;
    out << "1," << position << ',' << names[segment] << ',' << (busy ? "busy" : "idle")
        << ',' << cpu << ',' << begin.raw << ',' << end.raw << ',' << begin.utc << ',' << end.utc
        << ',' << begin.uncertainty << ',' << end.uncertainty << ',' << (ok ? "COMPLETE" : "INTERRUPTED") << '\n';
    out.flush(); ok = ok && bool(out);
  }
  (void)state;
  std::signal(SIGINT, old_int); std::signal(SIGTERM, old_term);
  if (sched_setaffinity(0, sizeof(saved), &saved)) ok = false;
  return ok ? 0 : (cancelled ? 130 : 1);
}
}
#endif
