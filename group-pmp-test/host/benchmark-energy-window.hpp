#ifndef BENCHMARK_ENERGY_WINDOW_HPP
#define BENCHMARK_ENERGY_WINDOW_HPP
#include <cstdlib>
#include <algorithm>
#include <csignal>
#include <cerrno>
#include <cstdint>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <string>
#include <sstream>
#include <vector>
#include <time.h>
#include <unistd.h>

namespace BenchmarkEnergy {
static const char marker[] = "keystone-core-energy-window-v2";
inline unsigned cores() {
  const char* s = std::getenv("GROUP_PMP_WORKER_CORES");
  if (!s) return 3;
  return s[0] >= '1' && s[0] <= '3' && !s[1] ? unsigned(s[0]-'0') : 0;
}
inline std::string env(const char* key) {
  const char* s = std::getenv(key); return s ? s : "";
}
inline uint64_t only_workers() {
  const char* s = std::getenv("GROUP_PMP_BENCH_ONLY_WORKERS");
  if (!s) return 0;
  for (uint64_t n = 1; n <= 15; ++n)
    if (std::to_string(n) == s) return n;
  return UINT64_MAX;
}
inline bool worker_selected(uint64_t n) {
  const uint64_t exact = only_workers();
  return !exact || n == exact;
}
inline std::string worker_label(uint64_t maximum) {
  return only_workers() ? std::to_string(only_workers()) : "1.." + std::to_string(maximum);
}
inline int gap_seconds() {
  const std::string s = env("GROUP_PMP_ENERGY_GAP_SECONDS");
  if (s.empty()) return 0;
  for (int n = 0; n <= 600; ++n) if (std::to_string(n) == s) return n;
  return -1;
}
inline bool sequential() { return env("GROUP_PMP_ENERGY_ORDER") == "sequential"; }
template<class T, class RNG>
inline void arrange_order(std::vector<T>& order, RNG& random) {
  if (!sequential()) std::shuffle(order.begin(), order.end(), random);
}
inline bool validate_workers(uint64_t maximum) {
  const std::string order = env("GROUP_PMP_ENERGY_ORDER");
  if ((!order.empty() && order != "random" && order != "sequential") ||
      gap_seconds() < 0 || ((sequential() || gap_seconds()) && env("GROUP_PMP_ENERGY_DIR").empty())) {
    std::cerr << "[core-energy] invalid order/gap or missing energy output directory" << std::endl;
    return false;
  }
  const uint64_t exact = only_workers();
  if (!exact) return true;
  if (exact > maximum || !env("GROUP_PMP_SECURITY_WORKER_SET").empty() ||
      !env("GROUP_PMP_SECURITY_CAPTURE_DIR").empty() ||
      !env("GROUP_PMP_MOTIVATION_WORKERS").empty() ||
      !env("GROUP_PMP_SQLITE_NEIGHBOR_ONLY").empty()) {
    std::cerr << "[core-energy] invalid exact Worker count or conflicting experiment selector" << std::endl;
    return false;
  }
  std::cout << "[core-energy] keystone-bench-exact-workers-v1 workers=" << exact
            << " extra_baseline_runs=0" << std::endl;
  return true;
}
inline std::string quote(const std::string& s) {
  std::string r = "\"";
  for (char c : s) { if (c == '"') r += '"'; r += c; }
  return r + '"';
}
struct Stamp {
  uint64_t raw = 0, utc = 0, uncertainty = 0;
  static uint64_t ns(clockid_t clock) {
    timespec t{};
    if (clock_gettime(clock, &t)) return 0;
    return uint64_t(t.tv_sec)*1000000000 + t.tv_nsec;
  }
  void capture() {
    uint64_t a = ns(CLOCK_MONOTONIC_RAW);
    utc = ns(CLOCK_REALTIME);
    uint64_t b = ns(CLOCK_MONOTONIC_RAW);
    raw = a + (b-a)/2; uncertainty = b-a;
  }
};
inline std::string& completed_id() { static std::string id; return id; }
inline bool sleep_until(uint64_t deadline, const volatile std::sig_atomic_t* stop) {
  while (!stop || !*stop) {
    const uint64_t now = Stamp::ns(CLOCK_MONOTONIC_RAW);
    if (!now) return false;
    if (now >= deadline) return true;
    const uint64_t left = std::min(deadline - now, UINT64_C(50000000));
    timespec delay{0, static_cast<long>(left)};
    if (nanosleep(&delay, nullptr) && errno != EINTR) return false;
  }
  return false;
}
inline bool pause_after_case(const volatile std::sig_atomic_t* stop) {
  const int seconds = gap_seconds();
  if (!seconds) return true;
  if (seconds < 0 || env("GROUP_PMP_ENERGY_DIR").empty() || completed_id().empty()) return false;
  std::ofstream log(env("GROUP_PMP_ENERGY_DIR") + "/gap-" + completed_id() + ".csv");
  if (!log) return false;
  Stamp start, end;
  start.capture();
  log << "run_id,requested_seconds,start_raw_ns,end_raw_ns,start_unix_ns,end_unix_ns,status\n"
      << quote(completed_id()) << ',' << seconds << ',' << start.raw << ",," << start.utc << ",,STARTED\n";
  log.flush();
  if (!log) return false;
  std::cout << "[core-energy] keystone-energy-capture-v1 gap_seconds=" << seconds
            << " after_run_id=" << completed_id() << " outside_measurement=1" << std::endl;
  const bool ok = start.raw && sleep_until(start.raw + uint64_t(seconds)*1000000000, stop);
  end.capture();
  log << quote(completed_id()) << ',' << seconds << ',' << start.raw << ',' << end.raw
      << ',' << start.utc << ',' << end.utc << ',' << (ok ? "COMPLETE" : "INTERRUPTED") << '\n';
  log.flush();
  return ok && bool(log);
}
struct LeaseSnapshot {
  uint64_t before = 0, after = 0;
  std::string csv;
  void capture() {
    const std::string path = env("GROUP_PMP_ENERGY_LEASE_STATS");
    if (path.empty()) return;
    before = Stamp::ns(CLOCK_MONOTONIC_RAW);
    std::ifstream source(path);
    std::ostringstream contents;
    if (source) contents << source.rdbuf();
    after = Stamp::ns(CLOCK_MONOTONIC_RAW);
    csv = contents.str();
  }
  void save(const std::string& id, const char* phase) const {
    if (env("GROUP_PMP_ENERGY_LEASE_STATS").empty()) return;
    std::ofstream out(env("GROUP_PMP_ENERGY_DIR") + "/lease-wait-" + id + "-" + phase + ".csv");
    std::istringstream input(csv);
    std::string line;
    if (!std::getline(input, line) || line.find("schema,epoch,cpu,") != 0) {
      out << "error\nmissing-or-invalid-driver-counters\n";
      return;
    }
    out << "run_id,boundary,read_start_raw_ns,read_end_raw_ns," << line << '\n';
    while (std::getline(input, line))
      if (!line.empty()) out << quote(id) << ',' << phase << ',' << before << ',' << after << ',' << line << '\n';
  }
};
class Window {
  std::ofstream file;
  bool enabled = false, finished = false;
  std::string metadata;
  std::string id;
  Stamp entry;
  LeaseSnapshot lease_begin, lease_end;
  struct DriverEvidence {
    struct Item {
      std::string key, prefix, csv;
      uint64_t before = 0, after = 0;
      Item(const char* k, const char* p) : key(k), prefix(p) {}
    };
    std::vector<Item> items;
    void capture() {
      items = {{"GROUP_PMP_ENERGY_IDLE_STATS", "lease-idle"},
               {"GROUP_PMP_ENERGY_DVFS_STATS", "lease-dvfs"}};
      for (auto& item : items) {
        const std::string path = env(item.key.c_str());
        if (path.empty()) continue;
        item.before = Stamp::ns(CLOCK_MONOTONIC_RAW);
        std::ifstream input(path);
        std::ostringstream contents;
        if (input) contents << input.rdbuf();
        item.after = Stamp::ns(CLOCK_MONOTONIC_RAW);
        item.csv = contents.str();
      }
    }
    void save(const std::string& id, const char* phase) const {
      for (const auto& item : items) {
        if (!item.before) continue;
        std::ofstream output(env("GROUP_PMP_ENERGY_DIR") + "/" + item.prefix + "-" + id + "-" + phase + ".csv");
        std::istringstream input(item.csv);
        std::string line;
        if (!std::getline(input, line) || line.find("schema,") != 0) {
          output << "error\nmissing-driver-evidence\n";
          continue;
        }
        output << "run_id,boundary,read_start_raw_ns,read_end_raw_ns," << line << '\n';
        while (std::getline(input, line))
          if (!line.empty()) output << quote(id) << ',' << phase << ',' << item.before << ',' << item.after << ',' << line << '\n';
      }
    }
  } idle_begin, idle_end;
public:
  Stamp start, stop;
  Window(uint64_t sample, const std::string& workload, uint64_t workers,
         uint64_t lanes, uint64_t bytes) {
    const std::string dir = env("GROUP_PMP_ENERGY_DIR");
    if (dir.empty()) return;
    enabled = true;
    static uint64_t sequence = 0;
    entry.capture();
    id = std::to_string(getpid()) + "-" + std::to_string(entry.raw)
                     + "-" + std::to_string(++sequence);
    file.open(dir + "/window-" + id + ".csv", std::ios::out);
    metadata = quote(id) + "," + std::to_string(sample) + "," +
      quote(env("GROUP_PMP_ENERGY_SUITE")) + "," + quote(workload) + "," +
      quote(env("GROUP_PMP_SQLITE_IO_MODE")) + "," +
      quote(env("GROUP_PMP_BENCH_CIPHER")) + "," +
      quote(env("GROUP_PMP_SQLITE_CACHE_MODE")) + "," +
      std::to_string(workers) + "," + std::to_string(cores()) + "," +
      std::to_string(lanes) + "," + std::to_string(bytes);
    file << "run_id,sample,suite,workload,mode,cipher,cache,worker_enclaves,worker_core_limit,active_worker_cores,total_bytes,status,case_start_unix_ns,case_end_unix_ns,window_start_unix_ns,window_end_unix_ns,window_start_raw_ns,window_end_raw_ns,window_seconds,benchmark_seconds,clock_pair_uncertainty_ns,realtime_minus_raw_delta_ns,scope\n";
    // A crash retains this STARTED row; only a later VALID row is usable.
    file << metadata << ",STARTED," << entry.utc;
    for (unsigned i = 0; i < 10; ++i) file << ',';
    file << "host-control-envelope\n";
    file.flush();
    std::cerr << "[energy-window] " << marker << " run_id=" << id
              << " sample=" << sample << " worker_core_limit=" << cores()
              << " active_worker_cores=" << lanes << " leased_cpus=1-3"
              << " host_master_cpu=0 utc_ns=" << entry.utc << std::endl;
    if (!env("GROUP_PMP_ENERGY_LEASE_STATS").empty())
      std::cerr << "[energy-window] keystone-lease-wait-window-v1" << std::endl;
    if (!env("GROUP_PMP_ENERGY_IDLE_STATS").empty())
      std::cerr << "[energy-window] keystone-lease-idle-window-v1" << std::endl;
  }
  bool good() const { return !enabled || bool(file); }
  const std::string& run_id() const { return id; }
  void begin() { if (enabled) { idle_begin.capture(); lease_begin.capture(); start.capture(); } }
  void end() { if (enabled) { stop.capture(); lease_end.capture(); idle_end.capture(); } }
  bool finish(bool valid, double seconds) {
    if (finished || !enabled) return true;
    finished = true;
    Stamp end; end.capture();
    // No CSV writes or sysfs reads inside the benchmark timing window.
    lease_begin.save(id, "begin");
    lease_end.save(id, "end");
    idle_begin.save(id, "begin");
    idle_end.save(id, "end");
    const bool complete = start.raw && stop.raw > start.raw;
    file << std::setprecision(17) << metadata << ','
         << (valid && complete ? "VALID" : "FAILED") << ',' << entry.utc << ','
         << end.utc << ',' << start.utc << ',' << stop.utc << ',' << start.raw
         << ',' << stop.raw << ',' << (complete ? (stop.raw-start.raw)/1e9 : 0)
         << ',' << seconds << ',' << (start.uncertainty+stop.uncertainty) << ','
         << (complete ? (int64_t(stop.utc)-int64_t(start.utc))-
                       (int64_t(stop.raw)-int64_t(start.raw)) : 0)
         << ",post-cache-reset-master-resume-to-master-and-workers-exit\n";
    file.flush();
    if (valid && complete && file) completed_id() = id;
    return bool(file);
  }
  ~Window() { if (!finished) finish(false, 0); }
};
}
#endif
