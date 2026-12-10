/* Included in the runner namespace: reuse group creation, slot assignment,
 * exclusive leases and OCALL dispatch without changing existing workloads. */
#include "../signing/protocol.h"
#include "../signing/crypto.h"
#include "../signing/admission.h"
#include "../signing/sync-audit.h"
#include "../signing/request-slo-dvfs.h"
#include "sign-dvfs.hpp"
#include "sign-prediction.hpp"
#include "sign-diagnostics.hpp"
#include "sign-energy-diagnostics.hpp"
#include "power-calibration.hpp"
#include <iomanip>

static std::string sign_hex(const uint8_t* data, size_t size) {
  static const char digits[] = "0123456789abcdef";
  std::string result(size * 2, '0');
  for (size_t i = 0; i < size; ++i) {
    result[i * 2] = digits[data[i] >> 4]; result[i * 2 + 1] = digits[data[i] & 15];
  }
  return result;
}

static int run_sign_prediction(int argc,char** argv) {
  uint64_t workers,requests,interval,burst,bytes,deadline,percentile,window;
  if(argc!=11 || !parse_csv_u64(argv[2],&workers) || workers<1 || workers>9 ||
      !parse_csv_u64(argv[3],&requests) || !requests || requests>100000 ||
      !parse_csv_u64(argv[4],&interval) || !interval || interval>60000000 ||
      !parse_csv_u64(argv[5],&burst) || !burst || burst>100000 ||
      !parse_csv_u64(argv[6],&bytes) || bytes>1024 ||
      !parse_csv_u64(argv[7],&deadline) || !deadline || deadline>60000 ||
      !parse_csv_u64(argv[8],&percentile) || !percentile || percentile>100 ||
      !parse_csv_u64(argv[9],&window) || window<20 || window>5000 || !argv[10][0]) {
    std::cerr<<"usage: --sign-predict workers requests interval-us burst bytes D-ms percentile W-ms round-prefix"<<std::endl;
    return 2;
  }
  const char* model_mode=std::getenv("GROUP_PMP_SIGN_PREDICTION_MODE");
  const bool sync=model_mode && !std::strcmp(model_mode,"sync");
  const char* profile=std::getenv("GROUP_PMP_SIGN_PREDICTION_PROFILE");
  try {
    return sign_write_prediction(argv[10],requests,interval,burst,bytes,workers,deadline,percentile,window,
        sync,std::getenv("GROUP_PMP_SIGN_SYNC_MODEL"),profile ? profile : "constant") ? 0 : 1;
  } catch(const std::exception& e) { std::cerr<<"[sign-predict] "<<e.what()<<std::endl; return 2; }
}

static int run_sign_service(int argc, char** argv) {
  const uint64_t lifecycle_begin = monotonic_raw_ns();
  uint64_t workers, requests, interval, burst, bytes;
  sign_execution_mode mode = SIGN_MODE_ASYNC;
  uint64_t reserves=0;
  uint64_t deadline_ms=100, percentile=95, window_ms=200;
  auto option = [&](const char* name,uint64_t* value,uint64_t lo,uint64_t hi) {
    const char* v=std::getenv(name);
    return !v || (parse_csv_u64(v,value) && *value>=lo && *value<=hi);
  };
  if (!option("GROUP_PMP_SIGN_DEADLINE_MS",&deadline_ms,1,60000) ||
      !option("GROUP_PMP_SIGN_PERCENTILE",&percentile,1,100) ||
      !option("GROUP_PMP_SIGN_DVFS_WINDOW_MS",&window_ms,20,5000)) return 2;
  uint64_t diagnostic_every=0;
  const char* diagnostic_env=std::getenv("GROUP_PMP_SIGN_WAIT_DIAGNOSTICS");
  if (diagnostic_env && (!parse_csv_u64(diagnostic_env,&diagnostic_every) || diagnostic_every>100000)) return 2;
  const char *pool_env=std::getenv("GROUP_PMP_SIGN_RESERVES");
  const bool high_load = argc == 10 && !std::strcmp(argv[9], "phase-750-1000-750");
  const bool sync_phase = argc == 10 && !std::strcmp(argv[9], "phase-200-1200-200");
  const bool phased = sync_phase || high_load || (argc == 10 && !std::strcmp(argv[9], "low-high-low"));
  if ((argc != 8 && argc != 9 && !phased) ||
      (argc >= 9 && !sign_parse_mode(argv[8], &mode)) ||
      (pool_env && (!parse_csv_u64(pool_env,&reserves) || reserves>SIGN_RESERVES_AUTO)) ||
      (reserves && mode!=SIGN_MODE_ASYNC) ||
      !parse_csv_u64(argv[2], &workers) || workers < 1 || workers > SIGN_MAX_WORKERS ||
      !parse_csv_u64(argv[3], &requests) || !requests || requests > SIGN_MAX_REQUESTS ||
      !parse_csv_u64(argv[4], &interval) || interval > 60000000 ||
      !parse_csv_u64(argv[5], &burst) || !burst || burst > SIGN_MAX_REQUESTS ||
      !parse_csv_u64(argv[6], &bytes) || bytes > SIGN_INPUT_MAX || !argv[7][0] ||
      (phased && (requests != (sync_phase ? 18000u : high_load ? 50000u : 16000u) ||
                  interval != (high_load ? 13333u : 50000u) || burst != 10)) ||
      sign_arrival_ns(requests, interval, burst) > UINT64_C(3000000000000)) {
    std::cerr << "usage: --sign-service workers:1..9 requests:1..100000 interval-us:0..60000000"
                 " burst:1..100000 input-bytes:0..1024 output-prefix [async|sync|sync-wave [low-high-low|phase-750-1000-750|phase-200-1200-200]] (schedule <=3000s)" << std::endl;
    return 2;
  }
  auto arrival = [&](uint64_t id) {
    if (sync_phase) return sign_200_1200_200_ns(id);
    if (high_load) return sign_750_1000_750_ns(id);
    return phased ? sign_low_high_low_ns(id) : sign_arrival_ns(id, interval, burst);
  };
  const std::string prefix = argv[7];
  FILE* csv = std::fopen((prefix + ".csv").c_str(), "wx");
  FILE* meta = csv ? std::fopen((prefix + ".meta").c_str(), "wx") : nullptr;
  if (!csv || !meta) {
    if (csv) std::fclose(csv);
    std::cerr << "[sign] output must be new and parent directory writable" << std::endl;
    return 2;
  }
  std::fprintf(meta, "schema=1\nservice=keystone-transit-bench-v2\nalgorithm=ecdsa-p256-sha256\n"
      "policy=public-benchmark-key-only\nkey_name=bench-sign\nkey_source=worker-sealing-derived\n"
      "signature_format=raw-r-s-hex\nvault_compatible=0\nnetwork=0\n"
      "placement=host-master-cpu0-workers-cpu1-3\nworkers=%llu\nrequests=%llu\n"
      "interval_us=%llu\nburst=%llu\ninput_bytes=%llu\n",
      (unsigned long long)workers, (unsigned long long)requests,
      (unsigned long long)interval, (unsigned long long)burst, (unsigned long long)bytes);
  std::fprintf(meta, "mode=%s\nsubmission_policy=%s\n",
      sign_mode_name(mode), sign_submission_policy(mode));
  std::fprintf(meta,"sync_revision=%s\nsign_protocol_version=%u\n"
      "response_handoff_evidence=mailbox-exchange-order\n",SIGN_SYNC_REVISION,SIGN_VERSION);
  std::fprintf(meta,"sync_dvfs_support=%s\n",SIGN_SYNC_DVFS_REVISION);
  std::fprintf(meta,"sync_audit_revision=%s\n",SIGN_SYNC_AUDIT_REVISION);
  std::fprintf(meta,"round_id=%s\ninput_sequence_id=%s\n",prefix.c_str(),
      sign_sequence_id(requests,interval,burst,bytes,phased?argv[9]:"constant").c_str());
  std::fprintf(meta,"slo_revision=sign-response-slo-v2\nslo_deadline_ns=%llu\n"
      "slo_required_ratio=%.2f\nslo_target_percentile=%llu\nslo_window_ms=%llu\n"
      "slo_clock=scheduled-arrival-to-host-receipt\nslo_percentile=nearest-rank\n"
      "slo_evaluation=post-service-all-requests\n",
      (unsigned long long)(deadline_ms*1000000),percentile/100.0,
      (unsigned long long)percentile,(unsigned long long)window_ms);
  if (phased) std::fprintf(meta, "arrival_profile=%s\nphase_seconds=%s\nphase_rates_rps=%s\n",
      argv[9],sync_phase ? "15,10,15" : "20,20,20",
      sync_phase ? "200,1200,200" : high_load ? "750,1000,750" : "200,400,200");
  std::fflush(meta);
  std::fprintf(meta,"reserve_config=sign-reserve-auto-v1\nreserve_policy=%s\n",
               reserves==SIGN_RESERVES_AUTO ? "per-lane-workers" : "explicit");
  for (unsigned lane=0;lane<3;++lane)
    std::fprintf(meta,"lane%u_reserve_slots=%llu\n",lane,
                 (unsigned long long)sign_lane_reserves(reserves,workers,lane));
  std::signal(SIGINT, request_stop); std::signal(SIGTERM, request_stop);
  const uint64_t hz = riscv_timebase_hz();
  const uint64_t flags = KEYSTONE_GROUP_LEASE_FLAG_REQUIRE_ISOLATION |
      KEYSTONE_GROUP_LEASE_FLAG_EXCLUSIVE | KEYSTONE_GROUP_LEASE_FLAG_HSM_REMOTE;
  const uint64_t mask = KEYSTONE_GROUP_EVENT_MASK(KEYSTONE_GROUP_EVENT_WORKERS_READY) |
      KEYSTONE_GROUP_EVENT_MASK(KEYSTONE_GROUP_EVENT_EXIT) |
      KEYSTONE_GROUP_EVENT_MASK(KEYSTONE_GROUP_EVENT_FAULT) |
      KEYSTONE_GROUP_EVENT_MASK(KEYSTONE_GROUP_EVENT_OCALL) |
      KEYSTONE_GROUP_EVENT_MASK(KEYSTONE_GROUP_EVENT_WATCHDOG) |
      KEYSTONE_GROUP_EVENT_MASK(KEYSTONE_GROUP_EVENT_HEARTBEAT);
  std::vector<SignSample> samples(requests);
  std::vector<EnclaveInstance> enclaves;
  std::set<uint64_t> worker_exits;
  Keystone::KeystoneDevice device;
  Params params;
  keystone_group_lease lease = {};
  keystone_group_perf_snapshot perf = {};
  sign_output output = {};
  sign_diag_clock diag_begin={},diag_end={};
  SignSyncHandoffTrace sync_trace(mode==SIGN_MODE_SYNC ? diagnostic_every : 0,requests);
  std::fprintf(meta,"wait_diagnostics=%s\nwait_diagnostic_every=%llu\n",
      diagnostic_every ? SIGN_DIAG_REVISION : "off",(unsigned long long)diagnostic_every);
  if (diagnostic_every) std::fprintf(meta,"diagnostic_only=1\nenergy_comparison_eligible=0\n"
      "wait_diagnostic_storage=private-stack-v2\n");
  uint64_t began = 0, ended = 0, sent = 0, received = 0, exchanges = 0, master_ns = 0;
  uint64_t wait_calls = 0, ready_events = 0, max_lateness = 0;
  uint64_t peak_outstanding = 0, submission_exchanges = 0;
  bool leased = false, ok = false, last_wait_ready = false;
  const char* algo_env = std::getenv("GROUP_PMP_SIGN_REQUEST_DVFS");
  const bool algo = algo_env && !std::strcmp(algo_env,"direct-energy");
  const char* sched_env = std::getenv("GROUP_PMP_SIGN_SCHEDULE");
  const bool scheduled = true;
  uint64_t batched_ready_events=0;
  uint64_t event_batch_generation=0, event_batch_calls=0, event_batch_records=0;
  uint64_t event_batch_empty=0, event_batch_max=0;
  sign_slo_dvfs controller;
  SignSyncModel sync_model;
  SignDeadlineCohorts cohorts;
  SignServicePolicy policy;
  controller.settings(deadline_ms,percentile,window_ms);
  cohorts.deadline_ns=deadline_ms*UINT64_C(1000000);
  struct Decision {
    uint64_t ns, window_ns, arrived, accepted, received, due, late, apply_ns;
    unsigned khz, actual_khz, feasible, supported, reason;
    bool closed, feedback_valid;
    double rate, completion, late_ratio, queue_delta;
    double capacity[4], latency[4], power[4], duration[4], energy[4];
    unsigned status[4];
    double raw_rate;
    uint64_t arrival_span_ns,arrival_span_count;
    bool arrival_span_used;
    unsigned energy_candidate,energy_confirm_count;
    unsigned method[4],extrapolated;
    double anchor_low[4],anchor_high[4];
  };
  std::vector<Decision> decisions;
  uint64_t decision_dropped=0;
  SignEnergyDiagnostics energy_diag(diagnostic_every!=0);
  PowerCalibration::Recorder calibration;
  uint64_t arrived = 0;
  auto sample_calibration = [&](uint64_t now,bool final_sample) {
    if (!calibration.enabled || (!final_sample && began+now<calibration.next_ns)) return;
    uint64_t released=arrived;
    while (released<requests && arrival(released+1)<=now) ++released;
    arrived=released;
    calibration.sample(began+now,released,output.accepted,received,final_sample);
    if (final_sample) calibration.end_ns=began+now;
  };
  auto observe_progress = [&](uint64_t now) {
    while (arrived < requests && arrival(arrived + 1) <= now) {
      const uint64_t stamp=arrival(arrived+1);
      ++arrived;
      if (!controller.arrivals.observe(stamp,arrived))
        throw std::runtime_error("nonmonotonic released signing arrival");
    }
    if (received>output.accepted || output.accepted>arrived)
      throw std::runtime_error("invalid signing controller progress counters");
    if (arrived==requests) controller.close_input();
    cohorts.advance(now,arrived,[&](uint64_t i) { return arrival(i+1); },
                    [&](uint64_t i) { return samples[i].received_ns; });
  };
  auto sample_pressure = [&](uint64_t now) {
    if (now < controller.next_ns || ended) return;
    // Count only released input, including Host backlog hidden by Master credits.
    observe_progress(now);
    controller.decide(now, arrived, received,output.accepted,cohorts);
    const bool changed=policy.requested!=controller.khz[controller.opp];
    policy.set(controller.khz[controller.opp]);
    const uint64_t applied=changed ? monotonic_raw_ns()-began : 0;
    if (changed) controller.applied(applied);
    Decision d={};
    d.ns=now; d.window_ns=controller.window_ns;
    d.arrived=arrived; d.accepted=output.accepted; d.received=received;
    d.due=controller.due_window; d.late=controller.late_window; d.apply_ns=applied;
    d.khz=policy.requested;
    std::ifstream actual_frequency(policy.dir+"/scaling_cur_freq");
    if (!(actual_frequency>>d.actual_khz)) d.actual_khz=0; // Unavailable, not zero MHz.
    d.feasible=controller.feasible_mask; d.supported=controller.supported_mask;
    d.reason=controller.slo_reason; d.closed=controller.input_closed;
    d.feedback_valid=controller.feedback_valid;
    d.rate=controller.arrival_rps; d.completion=controller.completion_rps;
    d.late_ratio=controller.late_ratio; d.queue_delta=controller.queue_delta;
    std::copy(controller.capacity,controller.capacity+4,d.capacity);
    std::copy(controller.latency_ms,controller.latency_ms+4,d.latency);
    std::copy(controller.power_mw,controller.power_mw+4,d.power);
    std::copy(controller.duration_s,controller.duration_s+4,d.duration);
    std::copy(controller.score_mj,controller.score_mj+4,d.energy);
    std::copy(controller.curve_status,controller.curve_status+4,d.status);
    std::copy(controller.curve_method,controller.curve_method+4,d.method);
    std::copy(controller.anchor_low_rps,controller.anchor_low_rps+4,d.anchor_low);
    std::copy(controller.anchor_high_rps,controller.anchor_high_rps+4,d.anchor_high);
    d.extrapolated=controller.extrapolated_mask;
    d.raw_rate=controller.raw_arrival_rps;
    d.arrival_span_ns=controller.arrivals.span_ns;
    d.arrival_span_count=controller.arrivals.span_count;
    d.arrival_span_used=controller.arrival_span_used;
    d.energy_candidate=controller.energy_candidate;
    d.energy_confirm_count=controller.energy_confirm_count;
    if (decisions.size()<8192) decisions.push_back(d); else ++decision_dropped;
  };
  auto sample_energy_state = [&](uint64_t now, bool final_sample) {
    if (!energy_diag.enabled || !began || (!final_sample && !energy_diag.due(now))) return;
    // Master counters are the last validated exchange, not a live trusted queue read.
    uint64_t released=arrived;
    while (released<requests && arrival(released+1)<=now) ++released;
    SignEnergyState r={now,began+now,released,sent,output.accepted,output.completed,received,
        output.pending,master_ns,exchanges,ready_events,wait_calls,event_batch_calls,
        event_batch_records,algo ? policy.requested : 0u,monotonic_raw_ns(),0,0};
    std::ifstream frequency("/sys/devices/system/cpu/cpufreq/policy0/scaling_cur_freq");
    r.frequency_valid=static_cast<bool>(frequency>>r.frequency_khz);
    energy_diag.append(r);
  };
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3600);
  auto check_deadline = [&]() {
    if (stop_requested || std::chrono::steady_clock::now() >= deadline)
      throw std::runtime_error("interrupted or service timeout");
  };
  auto accept_event = [&](const keystone_group_event_record& ev) {
    if (ev.queue_overflows || ev.error)
      throw std::runtime_error("worker event error/overflow");
    if (ev.event == KEYSTONE_GROUP_EVENT_WORKERS_READY) {
      if (ev.eid != (uint64_t)enclaves[0].enclave->getEid())
        throw std::runtime_error("wrong completion owner");
      ++ready_events;
      last_wait_ready = true;
      return true;
    }
    if (ev.event == KEYSTONE_GROUP_EVENT_EXIT && ev.value == 0 &&
        is_worker_eid(enclaves, ev.eid) && worker_exits.insert(ev.eid).second) return true;
    std::cerr << "[sign] worker event=" << ev.event << " eid=" << ev.eid << " status=" << ev.value << std::endl;
    throw std::runtime_error("worker failed or unexpected event");
  };
  auto wait_event = [&](uint64_t ms) {
    check_deadline();
    last_wait_ready = false;
    ++wait_calls;
    if (scheduled) {
      keystone_ioctl_group_wait_events batch = {};
      ++event_batch_calls;
      Error error = device.groupWaitEvents(kDefaultGroupId, mask, ms, &batch,
          KEYSTONE_GROUP_EVENT_BATCH_MAX, event_batch_generation);
      if (error == Error::GroupEventTimeout) { ++event_batch_empty; return false; }
      if (error != Error::Success || !batch.count || batch.count > KEYSTONE_GROUP_EVENT_BATCH_MAX ||
          batch.group_generation != event_batch_generation)
        throw std::runtime_error("worker event batch error");
      uint64_t ready = 0;
      for (uintptr_t i=0;i<batch.count;++i) {
        if (batch.events[i].group_generation != event_batch_generation)
          throw std::runtime_error("stale worker event batch");
        accept_event(batch.events[i]);
        if (batch.events[i].event == KEYSTONE_GROUP_EVENT_WORKERS_READY) ++ready;
      }
      event_batch_records += batch.count;
      event_batch_max = std::max<uint64_t>(event_batch_max,batch.count);
      if (ready > 1) batched_ready_events += ready-1;
      return true;
    }
    keystone_group_wait_event ev = {};
    Error error = device.groupWaitEvent(kDefaultGroupId, mask, ms, &ev);
    if (error == Error::GroupEventTimeout) return false;
    if (error != Error::Success) throw std::runtime_error("worker event error/overflow");
    const keystone_group_event_record record = {ev.group_generation,ev.hart_id,ev.eid,
        ev.event,ev.error,ev.value,ev.event_sequence,ev.scheduler_epoch,ev.queue_overflows};
    return accept_event(record);
  };
  try {
    if (PowerCalibration::requested()) {
      if (algo || diagnostic_every || mode==SIGN_MODE_SYNC_WAVE ||
          (!PowerCalibration::conditional_requested() &&
           (workers!=3 || (mode==SIGN_MODE_ASYNC && reserves!=1 && reserves!=SIGN_RESERVES_AUTO))))
        throw std::runtime_error("fixed calibration requires three Workers, Async K1 or per-worker Sync K0");
      calibration.init(prefix,"requests",requests,workers);
    }
    if (diagnostic_every) {
      std::ifstream parameter("/sys/module/keystone_driver/parameters/lease_path_trace");
      std::string enabled;
      if (!(parameter>>enabled) || enabled!="Y") throw std::runtime_error("enable lease_path_trace diagnostic driver");
    }
    if (sched_env && std::strcmp(sched_env,"common-energy"))
      throw std::runtime_error("scheduler mode retired; deploy common energy scheduler scripts");
    std::fprintf(meta,"request_scheduler=common-sign-energy-pipeline-v2\n"
        "enclave_scheduler=%s\nscheduler_fixed_slice_us=0\n",KEYSTONE_COMMON_ENERGY_SCHED_MARKER);
    if (algo_env && !algo) throw std::runtime_error("unknown signing energy controller");
    if (algo) {
      if (mode == SIGN_MODE_SYNC_WAVE || !controller.configure(static_cast<unsigned>(workers)))
        throw std::runtime_error("invalid request-DVFS topology");
      if(mode==SIGN_MODE_SYNC) {
        sync_model.load(std::getenv("GROUP_PMP_SIGN_SYNC_MODEL"));
        sync_model.apply(controller,workers,bytes,burst,percentile,window_ms,requests);
      }
      unsigned reserve_signature=0;
      for (unsigned lane=0;lane<3;++lane)
        reserve_signature|=static_cast<unsigned>(sign_lane_reserves(reserves,workers,lane))<<(2*lane);
      controller.context(static_cast<unsigned>(bytes),static_cast<unsigned>(burst),reserve_signature);
      // Only the declared initial arrival cadence is used, never future results.
      if(!controller.initialize(interval ? 1e6*burst/interval : 0))
        throw std::runtime_error("request model startup initialization");
      policy.init("/sys/devices/system/cpu/cpufreq/policy0",controller);
      decisions.reserve(8192);
      std::fprintf(meta,"dvfs_revision=%s\n",sign_slo_dvfs::revision());
      std::fprintf(meta,"dvfs_startup_policy=planned-initial-rate-model-energy-minimum\n"
          "dvfs_startup_rate_rps=%.12f\ndvfs_startup_reason=%u\ndvfs_startup_feasible_mask=%u\n",
          controller.startup_rate,controller.startup_reason,controller.startup_feasible_mask);
      std::fprintf(meta,"dvfs_algorithm=sign-paper-response-energy-v2\ndvfs_trace_schema=sign-paper-curves-v2\n"
          "dvfs_service_governor=userspace\ndvfs_initial_khz=%u\ndvfs_period_ms=%u\n"
          "dvfs_capacity_learning=disabled-frozen-calibration\ndvfs_drain_policy=hold-current-until-complete\n"
          "dvfs_idle_policy=hold-current\ndvfs_latency_forecast=stable-regime-piecewise-linear-response-quantile\n"
          "dvfs_arrival_estimator=complete-released-arrival-intervals\n"
          "dvfs_curve_rounding=matching-whole-microsecond-burst-interval\n"
          "dvfs_curve_exterior=nearest-two-stable-endpoints-below-frozen-capacity\n"
          "dvfs_curve_exterior_duration=reference-input-span-plus-nonnegative-tail-trend\n"
          "dvfs_curve_exterior_slopes=nonnegative-latency-and-power\n"
          "dvfs_capacity_saturation=fastest-best-effort-not-slo-feasible\n"
          "dvfs_energy_change_confirm_windows=2\ndvfs_slo_protection=immediate\n"
          "dvfs_energy_model=reference-full-window-power-times-duration\ndvfs_latency_forecast_is_guarantee=0\n",
          controller.khz[controller.opp],controller.window_ms);
      std::fprintf(meta,"dvfs_calibration=%s\ndvfs_calibration_sha256=%s\n"
          "dvfs_curve_model=%s\ndvfs_curve_source_sha256=%s\ndvfs_curve_points=%llu\n"
          "dvfs_curve_reference_requests=%llu\ndvfs_curve_window_ms=%u\ndvfs_curve_percentile=%u\n"
          "dvfs_curve_burst=%u\ndvfs_curve_input_bytes=%u\n",
          mode==SIGN_MODE_SYNC ? SignSyncModel::revision() : EnergyPriors::revision,
          mode==SIGN_MODE_SYNC ? sync_model.source_sha256.c_str() : EnergyPriors::source_sha256,
          mode==SIGN_MODE_SYNC ? SignSyncModel::revision() : SignCurvePriors::revision,
          mode==SIGN_MODE_SYNC ? sync_model.source_sha256.c_str() : SignCurvePriors::source_sha256,
          (unsigned long long)controller.curve_table().count,
          (unsigned long long)controller.curve_table().reference_requests,
          controller.curve_table().window_ms,controller.curve_table().percentile,
          controller.curve_table().burst,controller.curve_table().bytes);
      std::fprintf(meta,"dvfs_reference_workers=3\ndvfs_reference_lanes=3\n"
          "dvfs_reference_reserves_per_lane=%u\ndvfs_reference_transferred=%u\n"
          "dvfs_workers=%u\ndvfs_active_lanes=%u\ndvfs_max_workers_per_lane=%u\n"
          "dvfs_runtime_reserve_signature=%u\ndvfs_capacity_seed=unscaled-three-worker-reference\n"
          "dvfs_curve_scope=reference-estimate-not-target-certification\n"
          "dvfs_curve_unknown=exclude-candidate-fallback-fastest-if-none-feasible\n"
          "dvfs_curve_status=0:supported;1:missing;2:outside-range;3:context-mismatch;4:unstable-bracket;5:capacity-exceeded;6:insufficient-trend;7:invalid-trend\n"
          "dvfs_curve_methods=0:unavailable;1:measured;2:interpolated;3:extrapolated-low;4:extrapolated-high\n"
          "dvfs_selection_reasons=0:energy-hold;1:energy-change;2:no-due-hold;3:violation-hold;"
          "4:deadline-raise;5:no-feasible;6:drain-hold;7:idle-hold;8:missing;"
          "9:out-of-range;10:context-mismatch;11:energy-confirm;12:regime-gap;13:capacity-saturated;"
          "14:startup-model;15:startup-no-rate\n",
          mode==SIGN_MODE_SYNC ? 0u : 1u,controller.reference_topology_matched() ? 0u : 1u,controller.workers,controller.lanes,
          controller.max_per_lane,reserve_signature);
      std::cout << "[sign] controller=sign-paper-response-energy-v2 curves="
                << controller.curve_table().count << " revision=" << sign_slo_dvfs::revision()
                << " D_ms=" << deadline_ms
                << " percentile=" << percentile << " W_ms=" << window_ms << std::endl;
      if (!controller.curve_table().count)
        std::cerr << "[sign] WARNING: response/energy curves not calibrated; "
                     "best effort uses fastest measured capacity, not verified energy optimization"
                  << std::endl;
    }
    if (!hz || !pin_current_thread_to_cpu(kHousekeepingCpu, "sign-host-master") ||
        !configure_default_group(3) || !device.initDevice(params) ||
        !verify_loader_abi("loader.bin") || register_call(1, group_pmp_ocall_ack))
      throw std::runtime_error("group/loader/OCALL setup");
    for (uint64_t i = 0; i <= workers; ++i)
      add_instance(enclaves, i ? "sign-worker" : "sign-master",
          i ? "group-pmp-sign-worker.eapp_riscv" : "group-pmp-sign-master.eapp_riscv",
          kDefaultGroupId, workers + 1, kMixedYxstmSize, SIGN_UTM_BYTES,
          kMixedYxstmSliceSize, kFreeMemSize);
    if (!init_all(enclaves, "eyrie-rt", "loader.bin") || !finalize_all(enclaves))
      throw std::runtime_error("enclave initialization");
    uint8_t* utm = static_cast<uint8_t*>(enclaves[0].enclave->getSharedBuffer());
    if (!utm || enclaves[0].enclave->getSharedBufferSize() < SIGN_UTM_BYTES)
      throw std::runtime_error("Master UTM size");
    sign_config cfg = {SIGN_MAGIC, SIGN_VERSION, workers, requests, reserves,
                      mode==SIGN_MODE_SYNC ? 1u : 0u};
    const sign_schedule_config sched_cfg = {SIGN_SCHEDULE_MAGIC,scheduled ? 1u : 0u};
    std::memcpy(utm+SIGN_SCHEDULE_CONFIG_OFFSET,&sched_cfg,sizeof(sched_cfg));
    std::memset(utm+SIGN_SCHEDULE_STATS_OFFSET,0,sizeof(sign_schedule_stats));
    if (reserves) std::memset(utm+SIGN_POOL_STATS_OFFSET,0,sizeof(sign_pool_stats));
    std::memcpy(utm + SIGN_CONFIG_OFFSET, &cfg, sizeof(cfg));
    for (uint64_t i = 0; i <= workers; ++i) {
      auto* diag_utm=static_cast<uint8_t*>(enclaves[i].enclave->getSharedBuffer());
      if (!diag_utm || enclaves[i].enclave->getSharedBufferSize()<SIGN_UTM_BYTES)
        throw std::runtime_error("diagnostic config UTM bounds");
      const sign_diag_config diag_cfg={SIGN_DIAG_MAGIC,diagnostic_every,requests};
      std::memcpy(diag_utm+SIGN_DIAG_CONFIG_OFFSET,&diag_cfg,sizeof(diag_cfg));
      std::memset(diag_utm+SIGN_DIAG_OUTPUT_OFFSET,0,sizeof(sign_diag_header));
      if (i) {
        auto* w = static_cast<uint8_t*>(enclaves[i].enclave->getSharedBuffer());
        if (!w || enclaves[i].enclave->getSharedBufferSize() < SIGN_UTM_BYTES)
          throw std::runtime_error("Worker UTM size");
        std::memset(w + SIGN_WORKER_READY_OFFSET, 0, sizeof(uint64_t));
      }
      if (!bind_and_enqueue(enclaves[i], sm_hart_id_for_cpu(i ? 1 + ((i - 1) % 3) : 0)))
        throw std::runtime_error("bind/enqueue");
    }
    for (unsigned lane=0;lane<3;++lane)
      std::fprintf(meta,"lane%u_workers=%llu\n",lane,
                   (unsigned long long)((workers+2-lane)/3));
    if (scheduled) {
      keystone_ioctl_group_wait_events probe = {};
      if (device.groupWaitEvents(kDefaultGroupId, mask, 0, &probe, 0) != Error::Success || probe.count)
        throw std::runtime_error("deploy the batch-event driver and rebuilt SDK/runner");
      event_batch_generation = probe.group_generation;
      std::fprintf(meta,"event_fetch=driver-batch-v1\nreserve_publish_policy=home-first-early-reap-v2\n");
    }
    if (device.groupLeaseWorkers(kDefaultGroupId, flags, &lease) != Error::Success)
      throw std::runtime_error("worker lease");
    leased = true;
    // Key derivation is outside the service window. This UTM flag is merely a
    // Host startup hint; it is never used as authorization by Master/Workers.
    const auto warm_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    for (;;) {
      unsigned warmed = 0;
      for (uint64_t i = 1; i <= workers; ++i) {
        auto* w = static_cast<uint8_t*>(enclaves[i].enclave->getSharedBuffer());
        uint64_t value; std::memcpy(&value, w + SIGN_WORKER_READY_OFFSET, sizeof(value));
        if (value == SIGN_MAGIC) ++warmed;
      }
      if (warmed == workers) break;
      if (std::chrono::steady_clock::now() >= warm_deadline) throw std::runtime_error("key startup timeout");
      wait_event(1);
    }
    if (diagnostic_every) for (uint64_t i=1;i<=workers;++i) sign_diag_check(enclaves[i],diagnostic_every,false);
    bool master_exited = false;
    while (!master_exited) {
      check_deadline();
      uintptr_t value = 0;
      uint64_t eid = 0, event = 0, overflows = 0;
      uint64_t start = monotonic_raw_ns();
      Error error = device.groupRunMaster(kDefaultGroupId, &eid, &event, &value, nullptr, nullptr, &overflows);
      master_ns += monotonic_raw_ns() - start;
      if (overflows || error == Error::EnclaveFatalFault || event == KEYSTONE_GROUP_EVENT_FAULT ||
          event == KEYSTONE_GROUP_EVENT_WATCHDOG) throw std::runtime_error("Master fault");
      if (event == KEYSTONE_GROUP_EVENT_EXIT) {
        if (eid != (uint64_t)enclaves[0].enclave->getEid() || value || !output.done || received != requests) {
          std::cerr << "[sign] Master exit status=" << value << " received=" << received << std::endl;
          throw std::runtime_error("Master rejected protocol or incomplete shutdown");
        }
        master_exited = true;
        break;
      }
      if (event != KEYSTONE_GROUP_EVENT_OCALL) {
        if (error == Error::GroupNotRunnable) { wait_event(1); continue; }
        if (error == Error::EnclaveInterrupted || event == KEYSTONE_GROUP_EVENT_HOST_INTERRUPT ||
            event == KEYSTONE_GROUP_EVENT_INTERRUPTED) continue;
        throw std::runtime_error("unexpected Master event");
      }
      if (eid != (uint64_t)enclaves[0].enclave->getEid()) throw std::runtime_error("wrong Master eid");
      std::memcpy(&output, utm + SIGN_OUTPUT_OFFSET, sizeof(output));
      if (output.magic != SIGN_MAGIC || output.version != SIGN_VERSION || output.exchange != exchanges ||
          output.count > SIGN_BATCH || output.credits > SIGN_BATCH) throw std::runtime_error("output ABI");
      ++exchanges;
      if (!began) {
        if (diagnostic_every) {
          sign_diag_check(enclaves[0],diagnostic_every,false);
          sync_trace.check_master(utm);
          diag_begin=sign_diag_clock_read();
        }
        if (scheduled) {
          sign_schedule_stats stats;
          std::memcpy(&stats,utm+SIGN_SCHEDULE_STATS_OFFSET,sizeof(stats));
          if (stats.magic!=SIGN_SCHEDULE_MAGIC || stats.version!=KEYSTONE_REQUEST_SCHED_VERSION ||
              stats.enabled!=1) throw std::runtime_error("Master/SM request scheduler not enabled");
          std::fprintf(meta,"sm_request_scheduler_version=%llu\n",(unsigned long long)stats.version);
        }
        if (device.groupPerfQuery(kDefaultGroupId, KEYSTONE_GROUP_PERF_BEGIN, &perf) != Error::Success)
          throw std::runtime_error("begin counters");
        if (calibration.enabled) {
          // Resident service idle, with keys ready and no requests issued yet.
          calibration.idle_begin=monotonic_raw_ns();
          for (unsigned second=0;second<15;++second) {
            check_deadline();
            std::this_thread::sleep_for(std::chrono::seconds(1));
          }
          calibration.idle_end=monotonic_raw_ns();
          calibration.verify();
        }
        master_ns = 0;
        if (algo) {
          // Apply the forecast OPP before the first planned arrival, not after
          // charging an artificial high-frequency startup to the service window.
          policy.set(controller.khz[controller.opp]);
          controller.applied(0);
          std::ifstream actual(policy.dir+"/scaling_cur_freq");
          unsigned khz=0; actual>>khz;
          std::fprintf(meta,"dvfs_startup_applied_before_window=1\ndvfs_startup_actual_khz=%u\n",khz);
        }
        began = monotonic_raw_ns();
        calibration.start(began,0);
        sample_energy_state(monotonic_raw_ns()-began,false);
      }
      for (uint64_t i = 0; i < output.count; ++i) {
        const auto& r = output.responses[i];
        if (!r.id || r.id > sent || r.worker >= workers || r.key_version != 1 || r.status ||
            samples[r.id - 1].received_ns || r.accepted_tick > r.dispatch_tick ||
            r.dispatch_tick > r.start_tick || r.start_tick > r.finish_tick || r.finish_tick > r.complete_tick)
          throw std::runtime_error("duplicate/invalid result or timestamp order");
        auto& s = samples[r.id - 1];
        s.response = r; s.received_ns = monotonic_raw_ns() - began;
        s.receipt_exchange = output.exchange; ++received;
        if (received == requests) ended = began + s.received_ns;
      }
      sync_trace.record(SD_SYNC_HOST_RECEIPT,output);
      if (algo && output.count)
        observe_progress(samples[output.responses[output.count-1].id-1].received_ns);
      if (!ended || output.count) sample_energy_state(ended ? ended-began : monotonic_raw_ns()-began,ended!=0);
      if (!ended || output.count) sample_calibration(ended ? ended-began : monotonic_raw_ns()-began,ended!=0);
      sign_input input = {};
      if (algo && ended) policy.restore();
      input.magic = SIGN_MAGIC; input.version = SIGN_VERSION; input.exchange = output.exchange;
      const uint64_t budget = sign_admission_budget(mode, workers, output.credits, sent, received);
      /* Master reaps reserves after the home sweep. A full result mailbox
       * can leave more completions, and the final reap can still need a
       * sweep to publish STOP. Neither requires another Worker event. */
      bool wake = output.done != 0 || (reserves && output.count &&
          (output.count == SIGN_BATCH || received == requests));
      while (!wake) {
        check_deadline();
        uint64_t now = monotonic_raw_ns() - began;
        if (algo) sample_pressure(now);
        if (!ended) sample_energy_state(now,false);
        if (!ended) sample_calibration(now,false);
        while (sent < requests && input.count < budget &&
            arrival(sent + 1) <= now) {
          sign_make_request(&input.requests[input.count++], sent + 1, bytes);
          ++sent;
        }
        // Return receipt ownership even without another arrival. In particular,
        // the last results must release homes so Master can publish STOP.
        if (input.count || sign_receipt_ack_pending(mode,output.count)) break;
        uint64_t ms = 1000;
        if (sent < requests && budget) {
          const uint64_t next = arrival(sent + 1);
          ms = next > now ? std::min<uint64_t>(1000, (next - now + 999999) / 1000000) : 1;
        }
        if (algo && !ended && !(controller.quiet && !controller.opp && arrived==received)) {
          ms=std::min<uint64_t>(ms,(controller.next_ns-now+999999)/1000000);
        }
        if (energy_diag.enabled && !ended) {
          const uint64_t until=energy_diag.next_ns>now ? energy_diag.next_ns-now : 1;
          ms=std::min<uint64_t>(ms,(until+999999)/1000000);
        }
        if (calibration.enabled && !ended) {
          const uint64_t until=calibration.next_ns>began+now ? calibration.next_ns-began-now : 1;
          ms=std::min<uint64_t>(ms,(until+999999)/1000000);
        }
        wake = wait_event(ms);
      }
      std::memcpy(utm + SIGN_INPUT_OFFSET, &input, sizeof(input));
      __sync_synchronize();
      if (input.count) ++submission_exchanges;
      peak_outstanding = std::max(peak_outstanding, sent - received);
      const uint64_t published = monotonic_raw_ns() - began;
      sync_trace.record(SD_SYNC_HOST_INPUT,output);
      for (uint64_t i = 0; i < input.count; ++i) {
        const uint64_t id = input.requests[i].id;
        samples[id - 1].submitted_ns = published;
        max_lateness = std::max(max_lateness, published - arrival(id));
      }
      sync_trace.record(SD_SYNC_RESUME_BEGIN,output);
      if (!dispatch_and_resume_group_ocall(device, kDefaultGroupId, sm_hart_id_for_cpu(0),
              eid, value, &enclaves, "sign-master", true)) throw std::runtime_error("resume Master");
      sync_trace.record(SD_SYNC_RESUME_END,output);
    }
    while (worker_exits.size() != workers) {
      wait_event(1000);
      if (last_wait_ready) {
        // A final HSM completion can arrive after Master EXIT. Commit it so
        // the producer can finish its COMPUTE_DONE continuation and EXIT.
        uintptr_t value = 0;
        uint64_t eid = 0, event = 0, overflow = 0;
        Error error = device.groupRunMaster(kDefaultGroupId, &eid, &event, &value, nullptr, nullptr, &overflow);
        if (overflow || (error != Error::Success && error != Error::GroupNotRunnable &&
              error != Error::EnclaveInterrupted) || event == KEYSTONE_GROUP_EVENT_FAULT ||
            event == KEYSTONE_GROUP_EVENT_WATCHDOG)
          throw std::runtime_error("terminal completion commit");
      }
    }
    if (!ended || received != requests || output.accepted != requests || output.completed != requests ||
        device.groupPerfQuery(kDefaultGroupId, KEYSTONE_GROUP_PERF_FREEZE, &perf) != Error::Success)
      throw std::runtime_error("incomplete request accounting");
    if (device.groupReleaseWorkers(kDefaultGroupId, flags, &lease) != Error::Success)
      throw std::runtime_error("release lease");
    leased = false;
    if (diagnostic_every) {
      diag_end=sign_diag_clock_read();
      sign_diag_dump(prefix,enclaves,diagnostic_every,diag_begin,diag_end);
      sync_trace.dump(prefix,meta);
    }
    if (scheduled) {
      sign_schedule_stats stats;
      std::memcpy(&stats,utm+SIGN_SCHEDULE_STATS_OFFSET,sizeof(stats));
      if (stats.magic!=SIGN_SCHEDULE_MAGIC || stats.version!=KEYSTONE_REQUEST_SCHED_VERSION ||
          stats.enabled!=1) throw std::runtime_error("missing request scheduler statistics");
      std::fprintf(meta,"sched_sm_picks=%llu\nsched_reserve_picks=%llu\n"
          "sched_continuation_picks=%llu\nsched_aged_picks=%llu\nsched_immediate_offers=%llu\n"
          "sched_batched_ready_events=%llu\nsched_early_reaped=%llu\nsched_home_budget_deferrals=%llu\n"
          "sched_event_batch_calls=%llu\nsched_event_batch_records=%llu\n"
          "sched_event_batch_empty=%llu\nsched_event_batch_max=%llu\n",
          (unsigned long long)stats.picks,(unsigned long long)stats.reserve_picks,
          (unsigned long long)stats.continuation_picks,(unsigned long long)stats.aged_picks,
          (unsigned long long)stats.immediate_offers,(unsigned long long)batched_ready_events,
          (unsigned long long)stats.early_reaped,(unsigned long long)stats.home_budget_deferrals,
          (unsigned long long)event_batch_calls,(unsigned long long)event_batch_records,
          (unsigned long long)event_batch_empty,(unsigned long long)event_batch_max);
    }
    if (calibration.enabled) calibration.verify();
    // Verification and file output are deliberately outside the measured window.
    struct WorkerMeasure { uint64_t count=0, dispatch_wait=0, sign_elapsed=0, collect_wait=0; };
    std::vector<WorkerMeasure> measurements(workers);
    std::fprintf(csv, "schema,id,worker,key_version,scheduled_ns,submitted_ns,received_ns,latency_ns,"
        "arrival_lateness_ns,accepted_tick,dispatch_tick,sign_start_tick,sign_finish_tick,complete_tick,"
        "timebase_hz,verified,public_key_hex,signature_raw_rs_hex,dispatch_exchange,receipt_exchange,previous_id\n");
    std::vector<uint64_t> latencies;
    bool verified = true;
    for (uint64_t i = 0; i < requests; ++i) {
      const auto& s = samples[i]; const auto& r = s.response;
      if (r.worker>=workers || r.dispatch_tick>r.start_tick ||
          r.start_tick>r.finish_tick || r.finish_tick>r.complete_tick)
        throw std::runtime_error("invalid worker measurement timestamps");
      auto& measurement=measurements[r.worker];
      ++measurement.count;
      measurement.dispatch_wait+=r.start_tick-r.dispatch_tick;
      measurement.sign_elapsed+=r.finish_tick-r.start_tick;
      measurement.collect_wait+=r.complete_tick-r.finish_tick;
      sign_request req; sign_make_request(&req, i + 1, bytes);
      const bool valid = sign_verify(r.public_key, req.input, req.input_size, r.signature) &&
          !std::memcmp(r.public_key, samples[0].response.public_key, 64);
      verified = verified && valid;
      uint64_t scheduled = arrival(i + 1);
      uint64_t latency = s.received_ns - scheduled;
      latencies.push_back(latency);
      std::fprintf(csv, "1,%llu,%llu,1,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%u,%s,%s,%llu,%llu,%llu\n",
          (unsigned long long)r.id, (unsigned long long)r.worker, (unsigned long long)scheduled,
          (unsigned long long)s.submitted_ns, (unsigned long long)s.received_ns,
          (unsigned long long)latency, (unsigned long long)(s.submitted_ns - scheduled),
          (unsigned long long)r.accepted_tick, (unsigned long long)r.dispatch_tick,
          (unsigned long long)r.start_tick, (unsigned long long)r.finish_tick,
          (unsigned long long)r.complete_tick, (unsigned long long)hz, valid ? 1U : 0U,
          sign_hex(r.public_key, 64).c_str(), sign_hex(r.signature, 64).c_str(),
          (unsigned long long)r.dispatch_exchange,(unsigned long long)s.receipt_exchange,
          (unsigned long long)r.previous_id);
    }
    std::sort(latencies.begin(), latencies.end());
    const uint64_t on_time=static_cast<uint64_t>(std::upper_bound(latencies.begin(),latencies.end(),
        cohorts.deadline_ns)-latencies.begin());
    // Correctness PASS and SLO feasibility are separate, including for both native controls.
    std::fprintf(meta,"slo_on_time=%llu\nslo_late=%llu\nslo_on_time_ratio=%.9f\nslo_met=%u\n",
        (unsigned long long)on_time,(unsigned long long)(requests-on_time),
        static_cast<double>(on_time)/requests,SignDeadlineCohorts::met(on_time,requests,percentile) ? 1u : 0u);
    std::ofstream measured(prefix+"-workers.csv");
    measured << "worker,lane,rank,linux_cpu,requests,dispatch_to_start_ticks,sign_elapsed_ticks,finish_to_collect_ticks,timebase_hz\n";
    for (unsigned w=0;w<workers;++w) {
      const auto& v=measurements[w];
      measured << w << ',' << w%3 << ',' << w/3 << ',' << 1+w%3 << ','
               << v.count << ',' << v.dispatch_wait << ',' << v.sign_elapsed << ','
               << v.collect_wait << ',' << hz << '\n';
    }
    measured.close();
    if (!measured) throw std::runtime_error("worker measurement output failed");
    std::fprintf(meta, "window_begin_monotonic_raw_ns=%llu\nwindow_end_monotonic_raw_ns=%llu\n"
        "service_ns=%llu\nmaster_ioctl_ns_service_and_shutdown_including_kernel=%llu\nmaster_validation_ticks=%llu\n"
        "master_dispatch_ticks=%llu\nmaster_aggregate_ticks=%llu\ntimebase_hz=%llu\n"
        "master_exchanges=%llu\nhost_wait_calls=%llu\nworker_ready_events=%llu\n"
        "max_arrival_lateness_ns=%llu\np50_ns=%llu\np95_ns=%llu\np99_ns=%llu\n"
        "sm_context_switches=%llu\nsm_lane_wait_blocks=%llu\nsm_lane_wait_wakes=%llu\n",
        (unsigned long long)began, (unsigned long long)ended, (unsigned long long)(ended - began),
        (unsigned long long)master_ns, (unsigned long long)output.validation_ticks,
        (unsigned long long)output.dispatch_ticks, (unsigned long long)output.aggregate_ticks,
        (unsigned long long)hz, (unsigned long long)exchanges, (unsigned long long)wait_calls,
        (unsigned long long)ready_events, (unsigned long long)max_lateness,
        (unsigned long long)latencies[(requests - 1) / 2],
        (unsigned long long)latencies[(requests * 95 + 99) / 100 - 1],
        (unsigned long long)latencies[(requests * 99 + 99) / 100 - 1],
        (unsigned long long)perf.context_switch_count,
        (unsigned long long)perf.lane_wait_block_count, (unsigned long long)perf.lane_wait_wake_count);
    if (!verified) throw std::runtime_error("signature verification/key consistency failure");
    if (mode==SIGN_MODE_SYNC) {
      const auto audit=sign_audit_sync(samples,static_cast<unsigned>(workers));
      if (peak_outstanding>workers) throw std::runtime_error("Sync Host outstanding limit exceeded");
      std::fprintf(meta,"sync_invariants_pass=1\nsync_worker_peak_outstanding=1\n"
          "sync_dispatched_peak=%llu\nsync_refills=%llu\nsync_independent_refill_observed=%u\n"
          "sync_prior_exchange_refills=%llu\nsync_original_wave_refills=%llu\n",
          (unsigned long long)audit.peak,(unsigned long long)audit.refills,audit.witness_d ? 1u : 0u,
          (unsigned long long)audit.prior_exchange_refills,(unsigned long long)audit.original_wave_refills);
      std::cout<<"[sign-sync-proof] all="<<requests<<" verified; per_worker_max=1 global_max="
               <<peak_outstanding<<" refills="<<audit.refills<<std::endl;
      if (audit.witness_d) {
        const auto& a=samples[audit.witness_a-1]; const auto& d=samples[audit.witness_d-1];
        const auto& b=samples[audit.witness_b-1];
        std::cout<<"[sign-sync-proof] Host received A="<<a.response.id<<" worker="<<a.response.worker
                 <<" exchange="<<a.receipt_exchange<<"; Master dispatched D="<<d.response.id
                 <<" same_worker="<<d.response.worker<<" exchange="<<d.response.dispatch_exchange
                 <<"; B="<<b.response.id<<" worker="<<b.response.worker
                 <<" same-original-wave (A_dispatch="<<a.response.dispatch_exchange
                 <<" B_dispatch="<<b.response.dispatch_exchange<<") still outstanding (receipt_exchange="
                 <<b.receipt_exchange<<")"<<std::endl;
      } else std::cout<<"[sign-sync-proof] independent-refill witness NOT OBSERVED"<<std::endl;
    }
    std::fprintf(meta, "peak_outstanding=%llu\nsubmission_exchanges=%llu\n",
        (unsigned long long)peak_outstanding, (unsigned long long)submission_exchanges);
    sign_pool_stats pool = {};
    if (reserves) {
      std::memcpy(&pool,utm+SIGN_POOL_STATS_OFFSET,sizeof(pool));
      if (pool.magic!=SIGN_POOL_MAGIC || pool.k!=reserves || pool.offers!=pool.results ||
          pool.results>requests || pool.overlap>pool.results || pool.during_home_sign>pool.overlap ||
          pool.started_before_home_collected>pool.results)
        throw std::runtime_error("invalid reserve completion counters or stale Master image");
    }
    std::fprintf(meta,"reserve_slots_per_lane=%s\nreserve_published=%llu\nreserve_completed=%llu\n"
                 "reserve_published_before_home_sign_finish=%llu\nreserve_offer_misses=%llu\n",
                 reserves==SIGN_RESERVES_AUTO ? "auto" : std::to_string(reserves).c_str(),
                 (unsigned long long)pool.offers,(unsigned long long)pool.results,
                 (unsigned long long)pool.overlap,(unsigned long long)pool.late_offers);
    std::fprintf(meta,"reserve_published_during_home_sign=%llu\nreserve_started_before_home_collected=%llu\n",
                 (unsigned long long)pool.during_home_sign,(unsigned long long)pool.started_before_home_collected);
    std::fprintf(meta,"slo_evaluation_complete=1\n");
    ok = true;
  } catch (const std::exception& e) {
    std::cerr << "[sign] FAIL: " << e.what() << std::endl;
    std::fprintf(meta, "error=%s\nreceived=%llu\n", e.what(), (unsigned long long)received);
    std::fprintf(meta,"slo_evaluation_complete=0\n");
  }
  if (!calibration.dump(ok)) ok=false;
  if (energy_diag.enabled) {
    std::fprintf(meta,"energy_state_trace=sign-energy-state-v1\nenergy_state_period_ns=%llu\n"
        "energy_state_rows=%llu\nenergy_state_dropped=%llu\n",
        (unsigned long long)SignEnergyDiagnostics::period_ns(),
        (unsigned long long)energy_diag.records.size(),(unsigned long long)energy_diag.dropped);
    if (!energy_diag.dump(prefix)) ok=false;
  }
  if (algo) {
    try { policy.restore(); }
    catch (const std::exception& e) { std::cerr << e.what() << std::endl; ok=false; }
    std::ofstream trace(prefix + "-request-dvfs.csv");
    trace << std::setprecision(12)
          << "elapsed_ns,window_ns,arrived,master_accepted,received,pending,requested_khz,actual_khz,"
             "arrival_rps,completion_rps,pending_change,deadline_cohort_due,deadline_cohort_late,"
             "deadline_late_ratio,deadline_feedback_valid,input_closed,predicted_feasible_mask,"
             "curve_supported_mask,slo_reason,applied_elapsed_ns,"
             "capacity375,capacity500,capacity750,capacity1500,"
             "predicted_quantile375_ms,predicted_quantile500_ms,predicted_quantile750_ms,predicted_quantile1500_ms,"
             "reference_power375_mW,reference_power500_mW,reference_power750_mW,reference_power1500_mW,"
             "reference_time375_s,reference_time500_s,reference_time750_s,reference_time1500_s,"
             "model375_mJ,model500_mJ,model750_mJ,model1500_mJ,"
             "curve_status375,curve_status500,curve_status750,curve_status1500,"
             "raw_arrival_rps,arrival_span_ns,arrival_span_count,arrival_span_used,"
             "energy_candidate_opp,energy_confirm_count,"
             "curve_method375,curve_method500,curve_method750,curve_method1500,"
             "anchor_low375_rps,anchor_low500_rps,anchor_low750_rps,anchor_low1500_rps,"
             "anchor_high375_rps,anchor_high500_rps,anchor_high750_rps,anchor_high1500_rps,"
             "curve_extrapolated_mask\n";
    for (const auto& x : decisions) {
      trace << x.ns << ',' << x.window_ns << ',' << x.arrived << ',' << x.accepted << ','
            << x.received << ',' << x.arrived-x.received << ',' << x.khz << ',' << x.actual_khz
            << ',' << x.rate << ',' << x.completion << ',' << x.queue_delta << ',' << x.due
            << ',' << x.late << ',' << x.late_ratio << ',' << x.feedback_valid << ',' << x.closed
            << ',' << x.feasible << ',' << x.supported << ',' << x.reason << ',' << x.apply_ns;
      for (double v:x.capacity) trace << ',' << v;
      for (double v:x.latency) trace << ',' << v;
      for (double v:x.power) trace << ',' << v;
      for (double v:x.duration) trace << ',' << v;
      for (double v:x.energy) trace << ',' << v;
      for (unsigned v:x.status) trace << ',' << v;
      trace << ',' << x.raw_rate << ',' << x.arrival_span_ns << ',' << x.arrival_span_count
            << ',' << x.arrival_span_used << ',' << x.energy_candidate << ',' << x.energy_confirm_count;
      for (unsigned v:x.method) trace << ',' << v;
      for (double v:x.anchor_low) trace << ',' << v;
      for (double v:x.anchor_high) trace << ',' << v;
      trace << ',' << x.extrapolated << '\n';
    }
    trace.close();
    if (!trace) ok=false;
    std::fprintf(meta,"dvfs_predicted_infeasible_decisions=%llu\ndvfs_trace_dropped=%llu\n",
                 (unsigned long long)controller.infeasible_decisions,(unsigned long long)decision_dropped);
    std::fprintf(meta,"dvfs_insufficient_curve_decisions=%llu\n",
                 (unsigned long long)controller.insufficient_decisions);
    std::fprintf(meta,"dvfs_out_of_range_decisions=%llu\n",
                 (unsigned long long)controller.out_of_range_decisions);
    std::fprintf(meta,"dvfs_regime_gap_fallback_decisions=%llu\n",
                 (unsigned long long)controller.regime_gap_decisions);
    std::fprintf(meta,"dvfs_extrapolated_decisions=%llu\ndvfs_selected_extrapolated_decisions=%llu\n"
                 "dvfs_capacity_saturated_decisions=%llu\n",
                 (unsigned long long)controller.extrapolated_decisions,
                 (unsigned long long)controller.selected_extrapolated_decisions,
                 (unsigned long long)controller.capacity_saturated_decisions);
  }
  if (leased && device.groupReleaseWorkers(kDefaultGroupId, flags, &lease) != Error::Success) ok = false;
  destroy_instances(enclaves);
  const uint64_t lifecycle_end = monotonic_raw_ns();
  std::fprintf(meta, "lifecycle_begin_raw_ns=%llu\nlifecycle_end_raw_ns=%llu\n"
      "lifecycle_setup_through_destroy_ns=%llu\n",
      (unsigned long long)lifecycle_begin, (unsigned long long)lifecycle_end,
      (unsigned long long)(lifecycle_end - lifecycle_begin));
  std::fprintf(meta, "pass=%u\n", ok ? 1U : 0U);
  if (std::ferror(csv) || std::ferror(meta)) ok = false;
  if (std::fclose(csv)) ok = false;
  if (std::fclose(meta)) ok = false;
  std::cout << "[sign] " << (ok ? "PASS" : "FAIL") << " received=" << received
            << " requests=" << requests << " output=" << prefix << std::endl;
  return ok ? 0 : 1;
}
