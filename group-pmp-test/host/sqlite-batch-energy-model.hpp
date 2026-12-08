#ifndef KEYSTONE_SQLITE_BATCH_ENERGY_MODEL_HPP
#define KEYSTONE_SQLITE_BATCH_ENERGY_MODEL_HPP
#include <cmath>
#include <cstdint>
#include <stdexcept>

namespace SqliteEnergy {
// Paper Eq. (11): choose one OPP for the complete asynchronous batch.
// Whole-board power includes Host CPU0 and storage; do not add P0 again.
struct BatchModel {
  enum { count=4 };
  const unsigned khz[count]={375000,500000,750000,1500000};
  double power_mw[count]={}, bytes_s[count]={};
  double seconds[count]={}, energy_j[count]={}, joules_per_byte[count]={};
  unsigned opp=0;

  void select(uint64_t bytes,const double* power,const double* throughput) {
    if (!bytes) throw std::runtime_error("empty SQLite batch energy plan");
    for (unsigned f=0;f<count;++f) {
      if (!std::isfinite(power[f]) || power[f]<=0 ||
          !std::isfinite(throughput[f]) || throughput[f]<=0)
        throw std::runtime_error("invalid full-window SQLite power/throughput");
      power_mw[f]=power[f]; bytes_s[f]=throughput[f];
      seconds[f]=static_cast<double>(bytes)/bytes_s[f];
      joules_per_byte[f]=(power_mw[f]/1000)/bytes_s[f];
      energy_j[f]=joules_per_byte[f]*bytes;
      if (!std::isfinite(seconds[f]) || !std::isfinite(energy_j[f]) ||
          seconds[f]<=0 || energy_j[f]<=0)
        throw std::runtime_error("invalid SQLite energy prediction");
    }
    opp=0;
    for (unsigned f=1;f<count;++f)
      if (joules_per_byte[f]<joules_per_byte[opp]) opp=f;
  }
};
}
#endif
