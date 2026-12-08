/* Diagnostic-only Host observations. No scheduler or frequency decisions here. */
struct SignEnergyState {
  uint64_t elapsed_ns, raw_ns, arrived, submitted, accepted, completed, received;
  uint64_t master_pending, master_ioctl_ns, exchanges, ready_events, wait_calls;
  uint64_t event_batch_calls, event_batch_records, requested_khz;
  uint64_t frequency_read_raw_ns, frequency_khz, frequency_valid;
};

struct SignEnergyDiagnostics {
  enum { capacity = 20000 };
  static uint64_t period_ns() { return UINT64_C(200000000); }
  bool enabled;
  uint64_t next_ns=0, dropped=0;
  std::vector<SignEnergyState> records;
  explicit SignEnergyDiagnostics(bool on): enabled(on) {
    if (on) records.reserve(capacity);
  }
  bool due(uint64_t now) const { return enabled && now>=next_ns; }
  void append(SignEnergyState row) {
    if (!enabled) return;
    next_ns=row.elapsed_ns+period_ns();
    if (records.size()==capacity) { ++dropped; return; }
    records.push_back(row);
  }
  bool dump(const std::string& prefix) const {
    if (!enabled) return true;
    std::ofstream out(prefix+"-energy-state.csv");
    out << "schema,elapsed_ns,raw_ns,arrived,submitted,master_accepted,master_completed,received,"
           "master_pending,master_ioctl_ns,exchanges,ready_events,wait_calls,event_batch_calls,"
           "event_batch_records,requested_khz,frequency_read_raw_ns,frequency_khz,frequency_valid\n";
    for (const auto& r: records)
      out << "1," << r.elapsed_ns << ',' << r.raw_ns << ',' << r.arrived << ',' << r.submitted << ','
          << r.accepted << ',' << r.completed << ',' << r.received << ',' << r.master_pending << ','
          << r.master_ioctl_ns << ',' << r.exchanges << ',' << r.ready_events << ',' << r.wait_calls << ','
          << r.event_batch_calls << ',' << r.event_batch_records << ',' << r.requested_khz << ','
          << r.frequency_read_raw_ns << ',' << r.frequency_khz << ',' << r.frequency_valid << '\n';
    out.close();
    return !!out;
  }
};
