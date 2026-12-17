#!/bin/sh
# Local ECDSA beta sensitivity study. An SLO miss is a result, not a failed replay.
set -eu
cd "$(dirname "$0")"
usage() {
  echo 'sh ./run-sign-backlog.sh /study/root [pilot|sweep|all|validate|short800|grid]' >&2
  echo 'grid: 43 fixed beta=0.50 points x 3, including independent repeats of the two D400 screen points.' >&2
  echo 'pilot: 6 beta=0.25 + 6 matched originals. sweep: 30 other beta trials after pilot.' >&2
  echo 'validate: 24 wide-deadline trials + 6 short 600rps/D50 probes; short800: 6 optional 800rps/D200 probes. Both use off vs 0.50.' >&2
  exit 2
}
[ "$#" -ge 1 ] && [ "$#" -le 2 ] || usage
root=$1
phase=${2:-all}
dry=${SIGN_BACKLOG_DRY_RUN:-0}
case "$root" in /*) ;; *) usage ;; esac
case "$dry" in 0|1) ;; *) usage ;; esac
revision=sign-backlog-grid-w200-c1-b50-20261216
case "$phase" in
  grid)
    # Frozen curve grid: 49 high-only forecasts. Reuse the six independent
    # validate/short800 points, never the two D400 beta-selection points.
    points='700:50'
    for r in 800 900 1000 1100 1200 1300 1400 1500; do
      for ms in 50 100 200 400 800 1000; do
        case "$r:$ms" in
          800:200|800:800|800:1000|1000:800|1000:1000|1500:50) continue ;;
        esac
        points="$points $r:$ms"
      done
    done
    total=129 ;;
  validate) points='600:50 800:800 1000:800 800:1000 1000:1000'; total=30 ;;
  short800) points='800:200'; total=6 ;;
  pilot) total=12 ;;
  sweep) total=30 ;;
  all)
    sh ./run-sign-backlog.sh "$root" pilot
    [ "$dry" = 1 ] || sleep 10
    sh ./run-sign-backlog.sh "$root" sweep
    echo "[backlog] COMPLETE: 36 beta trials + 6 original controls; root=$root"
    exit 0 ;;
  *) usage ;;
esac
base="$root/$phase"
unset SIGN_SERVICE_DRY_RUN GROUP_PMP_SIGN_SLOT_TRACE GROUP_PMP_SIGN_SCHEDULE \
  GROUP_PMP_SIGN_REQUEST_DVFS GROUP_PMP_POWER_CALIBRATION GROUP_PMP_SIGN_SYNC_MODEL \
  GROUP_PMP_SIGN_WAIT_DIAGNOSTICS GROUP_PMP_SIGN_NETWORK_SOCKET GROUP_PMP_SIGN_NETWORK_MODEL \
  GROUP_PMP_SIGN_BACKLOG_STAGE GROUP_PMP_SIGN_BACKLOG_PRESET GROUP_PMP_SIGN_BACKLOG_BETA_PCT
export GROUP_PMP_SIGN_RECEIPT_TICKS=1
curve=a2655cbc4ce459004ddd187f162c80512d6e6e2309dac5fbb3bcb55a6863eede
deadline=400
check_cpus() {
  [ "$dry" = 1 ] || [ "$(cat /sys/devices/system/cpu/online)" = 0-3 ] || {
    echo '[backlog] CPU0-3 must be online; inspect worker leases first' >&2; exit 1
  }
}
check_cpus
if [ "$dry" = 1 ]; then
  export SIGN_SERVICE_DRY_RUN=1
else
  for marker in "$revision" "$curve" sign-v2-interpolation-only-20261211 master-accept-to-host-receipt-v1; do
    grep -aq "$marker" ./group-pmp-test-runner || { echo "Rebuild/deploy Host: missing $marker" >&2; exit 1; }
  done
  grep -q "$revision" ./run-sign-service.sh || { echo 'Deploy updated signing wrapper' >&2; exit 1; }
  if [ "$phase" != sweep ]; then
    [ ! -e "$root" ] || { echo "Use a new root: $root" >&2; exit 1; }
    mkdir -p "$root"
    sha256sum group-pmp-test-runner group-pmp-sign-master.eapp_riscv group-pmp-sign-worker.eapp_riscv \
      eyrie-rt loader.bin run-sign-service.sh prepare-enclave-power-mode.sh run-sign-backlog.sh \
      core-energy-telemetry.py > "$root/frozen-artifacts.sha256"
    if [ -r sign-source-revision.txt ]; then cp sign-source-revision.txt "$root/"; fi
    {
      printf '%s\n' "experiment=$revision" "curve_sha256=$curve"
      if [ "$phase" = pilot ]; then
        printf '%s\n' 'rates=800,1000;deadline_ms=400;percentile=95;start=controlled-750' \
          'model_ms=200;backlog_ms=200;confirm=1;beta=0.10,0.20,0.25,0.30,0.40,0.50' \
          'pilot=6+6-original;sweep=30;repeats=3;protection=until-end-of-input'
      else
        control=original
        if [ "$phase" = grid ]; then
          control=separate-native-matrix
          echo 'requires_same_revision_fixed50=600:50,800:200,800:800,800:1000,1000:800,1000:1000'
          echo 'independent_repeats=800:400,1000:400;selection=only-1500-feasible;no-retuning=1'
        fi
        printf '%s\n' "phase=$phase;rate_deadline_pairs=$points;rounds=$total" \
          'percentile=95;start=controlled-750;model_ms=200;backlog_ms=200;confirm=1' \
          "beta=0.50;control=$control;repeats=3;protection=until-end-of-input;D_le_200=boundary-probe"
      fi
      printf '%s\n' 'local=1;workers=3;lanes=3;reserve_per_lane=1;driver=N/Y/Y;requests=18000;bytes=256;burst=10' \
        'power_scope=first-planned-arrival-to-last-correct-response;meter=external;markers=pre-post'
    } > "$root/plan.meta"
  else
    [ -s "$root/pilot/checked.sha256" ] || { echo 'Run and check pilot first in the same root' >&2; exit 1; }
    grep -qx "experiment=$revision" "$root/plan.meta" || { echo 'Different pilot revision' >&2; exit 1; }
    sha256sum -c "$root/pilot/checked.sha256" >/dev/null
    sha256sum -c "$root/frozen-artifacts.sha256" >/dev/null
  fi
  mkdir "$base"
  echo 'order,rate_rps,interval_us,deadline_ms,repeat,arm,beta,q_up,q_down,start_khz,status,round_id,p95_ns,slo_met,protected,changes,plan_sha256' > "$base/completion.csv"
fi

# After the post-marker only. Check the actual trace rather than assuming that
# a successful replay exercised the requested beta. Never gate on SLO success.
record_round() {
  python3 - "$dir" "$beta" "$rate" "$interval" "$repeat" "$order" "$curve" "$revision" "$base" "$deadline" <<'PY'
import csv, hashlib, math, sys
from pathlib import Path

directory, beta, rate, interval, repeat, order, curve, revision, base, deadline = sys.argv[1:]
deadline_ns = int(deadline)*1000000
run, = Path(directory).glob('sign-*')
def require(ok, message):
    if not ok:
        raise SystemExit('[backlog] ' + message + ': ' + str(run))

def fields(name):
    return dict(line.split('=', 1) for line in (run/name).read_text().splitlines() if '=' in line)

meta = fields('r1.meta')
driver = fields('driver-enabled.txt')
require([driver.get(k) for k in ('lease_cpufreq','lease_wait_accounting','lease_idle_manage')] ==
        ['N','Y','Y'], 'wrong driver flags')
overlay = beta != 'off'
initial = 750000 if overlay else 1500000
require(meta.get('pass') == '1', 'signature replay failed')
expected = dict(mode='async', network=0, workers=3, requests=18000, interval_us=interval,
                burst=10, input_bytes=256, slo_target_percentile=95, slo_deadline_ns=deadline_ns,
                dvfs_service_governor='userspace', dvfs_curve_source_sha256=curve,
                dvfs_period_ms=200, dvfs_trace_dropped=0, dvfs_extrapolated_decisions=0,
                backlog_revision=revision, backlog_start='controlled-750', backlog_start_read_khz=750000,
                backlog_period_ms=200, backlog_confirm=1, backlog_entered=int(overlay),
                backlog_beta=beta if overlay else '', dvfs_model_initial_khz=1500000,
                dvfs_startup_feasible_mask=8, dvfs_startup_actual_khz=initial)
for k,v in expected.items():
    require(meta.get(k) == str(v), 'unexpected or missing ' + k)
for name in ('r1-request-dvfs.csv',f'r1-preplay-d{deadline}ms.csv','sync-markers.csv',
             'cpu-telemetry.csv','r1-workers.csv','r1.log'):
    require((run/name).stat().st_size > 0, 'empty ' + name)
with (run/'r1-enclave-latency.csv').open() as f:
    require(sum(1 for _ in f) == 18001, 'incomplete enclave clock')
plan = hashlib.sha256()
latencies = []
with (run/'r1.csv').open() as f:
    for n, row in enumerate(csv.DictReader(f)):
        scheduled = (n // 10) * int(interval) * 1000
        require(int(row['id']) == n+1 and row['verified'] == '1' and
                int(row['scheduled_ns']) == scheduled, 'bad signature, ID or input plan')
        plan.update(('%d,%d\n' % (n+1, scheduled)).encode('ascii'))
        latencies.append(int(row['received_ns']) - scheduled)
require(len(latencies) == 18000, 'incomplete round')
p95 = sorted(latencies)[17099]
require(int(meta['p95_ns']) == p95 and int(meta['slo_met']) == int(p95 <= deadline_ns), 'P95 mismatch')
up = down = protection = ''
if overlay:
    up = math.ceil(float(beta)*float(meta['backlog_capacity750_rps'])*int(deadline)/1000)
    down = up//2
    require(int(meta['backlog_up']) == up and int(meta['backlog_down']) == down and
            meta['backlog_dropped'] == '0', 'thresholds or trace drops')
    current, locked, changes, rows = initial, False, 0, 0
    with (run/'r1-backlog.csv').open() as f, (run/'r1-request-dvfs.csv').open() as trace:
        model_rows = csv.DictReader(trace)
        for row in csv.DictReader(f):
            rows += 1
            model = next(model_rows, None)
            require(model is not None and int(row['window_ns']) >= 200000000 and
                    row['elapsed_ns'] == row['model_elapsed_ns'] and row['warning'] == row['model_warning']
                    and all(row[k] == model[k] for k in ('elapsed_ns','window_ns','arrived','received','pending',
                            'deadline_cohort_due','deadline_cohort_late','requested_khz')),
                    'model/backlog windows differ')
            q = int(row['arrived']) - int(row['received'])
            due, late = int(row['deadline_cohort_due']), int(row['deadline_cohort_late'])
            warning = due > 0 and late*20 >= due
            require(row['beta'] == beta and q == int(row['pending']) and int(row['up']) == up
                    and int(row['down']) == down and int(row['warning']) == warning
                    and int(row['before_khz']) == current, 'invalid window counters')
            target, reason, count = current, 'hold', 0
            observed = float(model['arrival_rps'])
            eligible = (int(row['model_target_khz'])==1500000 and int(model['predicted_feasible_mask'])==8
                        and observed>0 and math.floor(1e7/observed+0.5)==int(interval)
                        and current in (750000,1500000))
            if int(row['input_closed']):
                reason = 'drain-hold'
            elif not eligible:
                target, reason = int(row['model_target_khz']), 'model'
            else:
                locked = locked or warning
                if locked:
                    target, reason = 1500000, 'protect'
                elif current == 750000 and q >= up:
                    target, reason = 1500000, 'backlog-up'
                elif current == 1500000 and q <= down:
                    count, target, reason = 1, 750000, 'backlog-down'
            require(row['reason'] == reason and int(row['low_count']) == count and
                    int(row['protected_high']) == locked and int(row['write_rc']) == 0 and
                    int(row['target_khz']) == int(row['requested_khz']) == target and
                    (int(row['applied_elapsed_ns']) > 0) == (target != current),
                    'unexpected control at window %d' % rows)
            changes += int(target != current)
            current = target
        require(next(model_rows, None) is None, 'missing backlog window')
    protection = int(locked)
    require(rows > 0 and rows == int(meta['backlog_rows']) and changes == int(meta['backlog_command_changes'])
            and protection == int(meta['backlog_protection_triggered']), 'incomplete command history')
require(int(meta['command_input_750_ns']) + int(meta['command_input_1500_ns']) == 1799*int(interval)*1000
        and int(meta['command_service_750_ns']) + int(meta['command_service_1500_ns']) == int(meta['service_ns']),
        'incomplete command residency')
with (Path(base)/'completion.csv').open('a', newline='') as f:
    csv.writer(f, lineterminator='\n').writerow([order,rate,interval,deadline,repeat,
        'backlog' if overlay else 'original',beta if overlay else '',up,down,750000,'COMPLETE',
        meta['round_id'],p95,meta['slo_met'],protection,meta['backlog_command_changes'],plan.hexdigest()])
print('[backlog] checked beta=%s Q=%s/%s P95=%.3fms SLO=%s protected=%s changes=%s' %
      (beta,up,down,p95/1e6,meta['slo_met'],protection,meta['backlog_command_changes']))
PY
}

completed=0
run_arm() {
  rate=$1
  beta=$2
  interval=$(((10000000+rate/2)/rate))
  order=$((completed+1))
  if [ "$beta" = off ]; then arm=original; else arm=beta-$beta; fi
  dir="$base/rate-$rate-d$deadline/repeat-$repeat/$arm"
  check_cpus
  [ "$dry" = 1 ] || sha256sum -c "$root/frozen-artifacts.sha256" >/dev/null
  echo "[backlog] $phase $order/$total rps=$rate D=$deadline repeat=$repeat arm=$arm start=750000"
  if sh ./run-sign-service.sh \
      --mode async --workers 3 --reserve-slots 1 --arrival-profile constant \
      --requests 18000 --interval-us "$interval" --burst 10 --input-bytes 256 --rounds 1 \
      --cpu-freq ondemand-enclave-algo --calibration off --slo-percentile 95 \
      --slo-deadline-ms "$deadline" --predict-deadlines-ms "$deadline" --dvfs-window-ms 200 \
      --backlog-beta "$beta" --backlog-start 750000 \
      --sync-marker pulse --cpu-sample-ms 1000 --gap-seconds 5 --wait-diagnostics 0 \
      --output "$dir" && { [ "$dry" = 1 ] || record_round; }; then
    completed=$order
  else
    echo "[backlog] FAILED: preserve $dir" >&2
    if [ "$dry" = 0 ]; then
      printf '%s,%s,%s,%s,%s,%s,%s,,,750000,FAILED,%s,,,,,\n' \
        "$order" "$rate" "$interval" "$deadline" "$repeat" "$arm" "$beta" "$dir" >> "$base/completion.csv"
    fi
    exit 1
  fi
  check_cpus
  if [ "$dry" = 0 ] && [ "$completed" -lt "$total" ]; then sleep 10; fi
}
for repeat in 1 2 3; do
  if [ "$phase" = grid ]; then
    for point in $points; do
      deadline=${point#*:}
      run_arm "${point%:*}" 0.50
    done
  elif [ "$phase" = validate ] || [ "$phase" = short800 ]; then
    # Adjacent matched arms; alternate which arm runs first across pairs and repeats.
    flip=$((repeat%2))
    for point in $points; do
      rate=${point%:*}
      deadline=${point#*:}
      if [ "$flip" = 1 ]; then arms='off 0.50'; else arms='0.50 off'; fi
      for value in $arms; do run_arm "$rate" "$value"; done
      flip=$((1-flip))
    done
  elif [ "$phase" = pilot ]; then
    # One controlled original and one beta=.25 trial per rate and repeat.
    if [ "$repeat" = 2 ]; then
      run_arm 1000 off; run_arm 1000 0.25
      run_arm 800 0.25; run_arm 800 off
    else
      run_arm 800 off; run_arm 800 0.25
      run_arm 1000 0.25; run_arm 1000 off
    fi
  else
    case "$repeat" in
      1) betas='0.10 0.30 0.50 0.20 0.40' ;;
      2) betas='0.50 0.40 0.20 0.30 0.10' ;;
      3) betas='0.20 0.10 0.40 0.50 0.30' ;;
    esac
    flip=$((repeat%2))
    for value in $betas; do
      if [ "$flip" = 1 ]; then rates='800 1000'; else rates='1000 800'; fi
      for r in $rates; do run_arm "$r" "$value"; done
      flip=$((1-flip))
    done
  fi
done
[ "$completed" = "$total" ] || exit 1
if [ "$dry" = 0 ]; then
  sha256sum "$root/frozen-artifacts.sha256" "$root/plan.meta" "$base/completion.csv" > "$base/checked.sha256"
fi
echo "[backlog] COMPLETE rounds=$completed phase=$phase root=$base"
