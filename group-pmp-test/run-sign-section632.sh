#!/bin/sh
# Figure 9 only: the remaining 30 frozen-grid cells, three independent rounds each.
set -eu
cd "$(dirname "$0")"
[ "$#" -eq 1 ] || { echo 'Usage: sh ./run-sign-section632.sh /absolute/new-root' >&2; exit 2; }
root=$1
case "$root" in /*) ;; *) echo 'Absolute output path required' >&2; exit 2 ;; esac
dry=${SECTION632_DRY_RUN:-0}
case "$dry" in 0|1) ;; *) exit 2 ;; esac
unset MATRIX_DRY_RUN SIGN_BACKLOG_DRY_RUN SIGN_SERVICE_DRY_RUN \
  CALIBRATION_DRY_RUN CORE_ENERGY_DRY_RUN NETWORK_CALIBRATION_DRY_RUN \
  GROUP_PMP_SIGN_SLOT_TRACE GROUP_PMP_SIGN_SCHEDULE GROUP_PMP_SIGN_WAIT_DIAGNOSTICS \
  GROUP_PMP_SQLITE_BLOCK_LATENCY GROUP_PMP_SIGN_REQUEST_DVFS GROUP_PMP_POWER_CALIBRATION \
  GROUP_PMP_SIGN_SYNC_MODEL GROUP_PMP_SIGN_NETWORK_SOCKET GROUP_PMP_SIGN_NETWORK_MODEL \
  GROUP_PMP_SIGN_BACKLOG_STAGE GROUP_PMP_SIGN_BACKLOG_PRESET GROUP_PMP_SIGN_BACKLOG_BETA_PCT
export GROUP_PMP_SIGN_RECEIPT_TICKS=1
revision=sign-backlog-grid-w200-c1-b50-20261216
curve=a2655cbc4ce459004ddd187f162c80512d6e6e2309dac5fbb3bcb55a6863eede
base="$root/grid"
check_cpus() {
  [ "$dry" = 1 ] || [ "$(cat /sys/devices/system/cpu/online)" = 0-3 ] || {
    echo '[632] CPU0-3 must be online. Inspect worker leases before continuing.' >&2
    exit 1
  }
}
check_cpus
if [ "$dry" = 1 ]; then
  export SIGN_SERVICE_DRY_RUN=1
else
  [ ! -e "$root" ] || { echo "[632] Use a new directory: $root" >&2; exit 1; }
  for marker in "$revision" "$curve" sign-v2-interpolation-only-20261211 \
      sign-response-slo-v2 master-accept-to-host-receipt-v1; do
    grep -aq "$marker" ./group-pmp-test-runner || {
      echo "[632] Rebuild and deploy frozen Host, Master and Worker. Missing $marker" >&2; exit 1
    }
  done
  grep -q "$revision" ./run-sign-service.sh || { echo '[632] Wrong wrapper version' >&2; exit 1; }
  mkdir -p "$root"
  mkdir "$base"
  sha256sum group-pmp-test-runner group-pmp-sign-master.eapp_riscv \
    group-pmp-sign-worker.eapp_riscv eyrie-rt loader.bin prepare-enclave-power-mode.sh \
    core-energy-telemetry.py run-sign-service.sh run-sign-section632.sh > "$root/frozen-artifacts.sha256"
  if [ -r sign-source-revision.txt ]; then cp sign-source-revision.txt "$root/"; fi
  printf '%s\n' "experiment=$revision" "curve_sha256=$curve" \
    'scope=section632-figure9-gaps;points=30;repeats=3;rounds=90' \
    'mode=async;network=0;workers=3;reserve_per_lane=1;driver=N/Y/Y' \
    'requests=18000;bytes=256;burst=10;percentile=95;model_ms=200;confirm=1' \
    'beta=0.50;controlled_start_khz=750000;protection=until-end-of-input' \
    'latency=scheduled-arrival-to-host-receipt;meter=external;markers=pre-post' \
    'power_scope=first-planned-arrival-to-last-correct-response' > "$root/plan.meta"
  echo 'order,rate_rps,interval_us,deadline_ms,repeat,arm,beta,q_up,q_down,start_khz,status,round_id,p95_ns,slo_met,protected,changes,plan_sha256' > "$base/completion.csv"
fi

# After the post-marker: a genuine deadline miss remains a valid result.
audit() {
  python3 - "$out" "$base" "$order" "$rate" "$interval" "$deadline" "$repeat" "$revision" "$curve" <<'PY'
import csv, hashlib, math, sys
from pathlib import Path

out, base, order, rate, interval, deadline, repeat, revision, curve = sys.argv[1:]
run, = Path(out).glob('sign-*')
def require(ok, why):
    if not ok:
        raise SystemExit('[632] ' + why + ': ' + str(run))
def fields(name):
    return dict(t.split('=',1) for t in (run/name).read_text().splitlines() if '=' in t)
m = fields('r1.meta')
driver = fields('driver-enabled.txt')
require([driver.get(k) for k in ('lease_cpufreq','lease_wait_accounting','lease_idle_manage')] ==
        ['N','Y','Y'], 'wrong driver flags')
limit = int(deadline)*1000000
expected = dict(mode='async', network=0, workers=3, requests=18000, interval_us=interval,
                burst=10, input_bytes=256, workload='sign', sign_protocol_version=3,
                slo_target_percentile=95, slo_clock='scheduled-arrival-to-host-receipt',
                slo_deadline_ns=limit, dvfs_service_governor='userspace',
                dvfs_curve_source_sha256=curve, dvfs_startup_feasible_mask=8,
                dvfs_period_ms=200, dvfs_trace_dropped=0, dvfs_extrapolated_decisions=0,
                backlog_beta='0.50', backlog_revision=revision, backlog_start='controlled-750',
                backlog_period_ms=200, backlog_confirm=1, backlog_entered=1, backlog_dropped=0,
                backlog_start_read_khz=750000, dvfs_startup_actual_khz=750000,
                dvfs_model_initial_khz=1500000, lane0_reserve_slots=1,
                lane1_reserve_slots=1, lane2_reserve_slots=1)
expected['pass'] = 1
for key, value in expected.items():
    require(m.get(key)==str(value), 'wrong or missing '+key)
for name in ('r1-request-dvfs.csv',f'r1-preplay-d{deadline}ms.csv','sync-markers.csv',
             'cpu-telemetry.csv','r1-workers.csv','r1.log'):
    require((run/name).stat().st_size>0, 'empty '+name)
with (run/'r1-enclave-latency.csv').open() as f:
    require(sum(1 for _ in f)==18001, 'incomplete auxiliary timing')
plan = hashlib.sha256()
times = []
with (run/'r1.csv').open() as f:
    for n, row in enumerate(csv.DictReader(f)):
        t = n//10*int(interval)*1000
        require(int(row['id'])==n+1 and row['verified']=='1' and int(row['scheduled_ns'])==t
                and int(row['received_ns'])>=t, 'invalid request sequence or signature')
        times.append(int(row['received_ns'])-t)
        plan.update(f'{n+1},{t}\n'.encode('ascii'))
require(len(times)==18000, 'incomplete replay')
p95 = sorted(times)[17099]
require(int(m['p95_ns'])==p95 and int(m['slo_met'])==int(p95<=limit), 'wrong P95 or SLO')
up = math.ceil(0.5*float(m['backlog_capacity750_rps'])*int(deadline)/1000)
require(int(m['backlog_up'])==up and int(m['backlog_down'])==up//2, 'wrong thresholds')
with (run/'r1-backlog.csv').open() as f, (run/'r1-request-dvfs.csv').open() as g:
    model = csv.DictReader(g)
    rows = changes = 0
    current = 750000
    for row in csv.DictReader(f):
        point = next(model, None)
        require(point and all(point[k]==row[k] for k in ('elapsed_ns','requested_khz','pending'))
                and row['beta']=='0.50' and int(row['window_ns'])>=200000000
                and row['write_rc']=='0' and int(row['before_khz'])==current
                and row['target_khz']==row['requested_khz'], 'bad controller trace')
        rows += 1
        changes += int(row['requested_khz'])!=current
        current = int(row['requested_khz'])
    require(next(model,None) is None and rows==int(m['backlog_rows'])>0
            and changes==int(m['backlog_command_changes']), 'incomplete controller trace')
require(int(m['command_service_750_ns'])+int(m['command_service_1500_ns'])==int(m['service_ns']),
        'incomplete service residency')
with (Path(base)/'completion.csv').open('a', newline='') as f:
    csv.writer(f,lineterminator='\n').writerow([order,rate,interval,deadline,repeat,'backlog',
        '0.50',up,up//2,750000,'COMPLETE',m['round_id'],p95,m['slo_met'],
        m['backlog_protection_triggered'],changes,plan.hexdigest()])
print('[632] PASS P95=%.3fms SLO=%s' % (p95/1e6,m['slo_met']))
PY
}

done_count=0
for repeat in 1 2 3; do
  for rate in 800 1000 1100 1200 1300 1500; do
    interval=$(((10000000+rate/2)/rate))
    for deadline in 50 100 200 400 800 1000; do
      # Previously validated beta points; 1500/D50 has no eligible OPP.
      # The two D400 screening points need independent measurements.
      case "$rate:$deadline" in
        800:200|800:800|800:1000|1000:800|1000:1000|1500:50) continue ;;
      esac
      check_cpus
      order=$((done_count+1))
      out="$base/rate-$rate-d$deadline/repeat-$repeat/beta-0.50"
      [ "$dry" = 1 ] || sha256sum -c "$root/frozen-artifacts.sha256" >/dev/null
      echo "[632] $order/90 rate=$rate D=$deadline repeat=$repeat"
      if sh ./run-sign-service.sh \
          --mode async --workers 3 --reserve-slots 1 --arrival-profile constant \
          --requests 18000 --interval-us "$interval" --burst 10 --input-bytes 256 --rounds 1 \
          --cpu-freq ondemand-enclave-algo --calibration off --slo-percentile 95 \
          --slo-deadline-ms "$deadline" --predict-deadlines-ms "$deadline" --dvfs-window-ms 200 \
          --backlog-beta 0.50 --backlog-start 750000 \
          --sync-marker pulse --cpu-sample-ms 1000 --gap-seconds 5 --wait-diagnostics 0 \
          --output "$out" && { [ "$dry" = 1 ] || audit; }; then
        done_count=$order
      else
        echo "[632] FAILED; preserve $out and the meter trace" >&2
        if [ "$dry" = 0 ]; then
          echo "$order,$rate,$interval,$deadline,$repeat,backlog,0.50,,,750000,FAILED,$out,,,,," >> "$base/completion.csv"
        fi
        exit 1
      fi
      check_cpus
      if [ "$dry" = 0 ] && [ "$done_count" -lt 90 ]; then sleep 10; fi
    done
  done
done
[ "$done_count" = 90 ] || exit 1
if [ "$dry" = 0 ]; then
  [ "$(wc -l < "$base/completion.csv")" -eq 91 ] || exit 1
  sha256sum "$root/frozen-artifacts.sha256" "$root/plan.meta" "$base/completion.csv" > "$base/checked.sha256"
fi
echo "[632] COMPLETE rounds=$done_count dry_run=$dry output=$root"
