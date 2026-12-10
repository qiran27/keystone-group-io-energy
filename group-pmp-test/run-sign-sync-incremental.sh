#!/bin/sh
# Section 4.3, 2026-12-09: collect only currently executable missing evidence.
set -eu
cd "$(dirname "$0")"
root=${1:-/sign-service/sync-incremental-v1}
stage=${2:-a}
rounds=${3:-3}
input=${4:-}
[ "$#" -le 4 ] || exit 2
profile=constant
model=
case "$root" in /*) ;; *) echo 'Use an absolute output directory' >&2; exit 2 ;; esac
case "$rounds" in 1|2|3) ;; *) echo 'Use 1..3 repeats; formal results require 3' >&2; exit 2 ;; esac
case "$stage" in
  a) points='600:750000 1500:1500000 2000:1500000'; expected=$((rounds*3)); calibration=off; flags=N/N/N; purpose=evaluation ;;
  a-gap) points='600:750000'; expected=$rounds; calibration=off; flags=N/N/N; purpose=evaluation ;;
  capacity) points='1500:375000 1500:500000 1500:750000 2000:1500000'; expected=$((rounds*4)); calibration=fixed; flags=N/Y/Y; purpose=training/capacity ;;
  points)
    [ -r "$input" ] || { echo 'points requires a generated gap-plan.csv as argument 4' >&2; exit 2; }
    points= expected=0 rounds=1 calibration=fixed flags=N/Y/Y purpose=training/curves
    exec 3< "$input"
    IFS= read -r header <&3
    [ "$(printf '%s' "$header" | tr -d '\r')" = rate_rps,fixed_khz,repeat ] || exit 2
    while IFS=, read -r ar af an <&3; do
      an=$(printf '%s' "$an" | tr -d '\r')
      case "$ar" in 200|600|1200|1500) ;; *) exit 2 ;; esac
      case "$af" in 375000|500000|750000|1500000) ;; *) exit 2 ;; esac
      case "$an" in 1|2|3) ;; *) exit 2 ;; esac
      case " $points " in *" $ar:$af:$an "*) echo 'Duplicate gap row' >&2; exit 2 ;; esac
      points="$points $ar:$af:$an"; expected=$((expected+1))
    done
    exec 3<&- ;;
  b|c)
    model=$input
    [ -n "$model" ] || { echo 'b/c require frozen Sync model.csv as argument 4' >&2; exit 2; }
    case "$model" in /*) ;; *) echo 'Model path must be absolute' >&2; exit 2 ;; esac
    calibration=off flags=N/Y/Y purpose=evaluation
    if [ "$stage" = b ]; then
      points='600:ondemand-enclave-idle 600:ondemand-enclave-algo 1200:ondemand-enclave-idle 1200:ondemand-enclave-algo 1500:ondemand-enclave-idle 1500:ondemand-enclave-algo'
      expected=$((rounds*6))
    else
      points='200:ondemand-enclave-idle 200:ondemand-enclave-algo'
      profile=phase-200-1200-200; expected=$((rounds*2)); purpose=evaluation-phase
    fi ;;
  *) echo 'usage: run-sign-sync-incremental.sh ROOT a|a-gap|capacity|points|b|c [1..3] [PLAN_OR_MODEL]' >&2; exit 2 ;;
esac
dry=${SYNC_INCREMENTAL_DRY_RUN:-0}
case "$dry" in 0|1) ;; *) exit 2 ;; esac
unset CALIBRATION_DRY_RUN SIGN_SERVICE_DRY_RUN CORE_ENERGY_DRY_RUN \
  GROUP_PMP_SIGN_SLOT_TRACE GROUP_PMP_SIGN_SCHEDULE \
  GROUP_PMP_SIGN_WAIT_DIAGNOSTICS GROUP_PMP_SQLITE_BLOCK_LATENCY \
  GROUP_PMP_SIGN_REQUEST_DVFS GROUP_PMP_POWER_CALIBRATION
[ "$dry" != 1 ] || export SIGN_SERVICE_DRY_RUN=1
check_cpus() {
  [ "$dry" != 1 ] || return 0
  online=$(cat /sys/devices/system/cpu/online)
  [ "$online" = 0-3 ] || { echo "Unexpected online CPUs: $online; stop and recover" >&2; exit 1; }
}
if [ "$dry" != 1 ]; then
  [ ! -e "$root" ] || { echo "Preserve existing data; choose a new directory: $root" >&2; exit 1; }
  check_cpus
  grep -aq 'sign-sync-per-worker-v1-20261208' ./group-pmp-test-runner || {
    echo 'Deploy per-worker Sync runner, Master and Worker together (protocol 2)' >&2; exit 1;
  }
  mkdir -p "$root"
  if [ -n "$model" ]; then
    [ -r "$model" ] || { echo 'Missing frozen model' >&2; exit 1; }
    cp "$model" "$root/frozen-sync-model.csv"
    model="$root/frozen-sync-model.csv"
    sha256sum "$model" > "$root/model.sha256"
  fi
  if [ "$stage" = points ]; then cp "$input" "$root/gap-plan.csv"; fi
  sha256sum group-pmp-test-runner group-pmp-sign-master.eapp_riscv \
    group-pmp-sign-worker.eapp_riscv run-sign-service.sh run-sign-sync-incremental.sh > "$root/artifacts.sha256"
  if [ -r sign-source-revision.txt ]; then cp sign-source-revision.txt "$root/"; fi
  printf 'sequence,case_id,origin,purpose,rate_rps,interval_us,cpu_policy,repeat,driver_flags,output\n' > "$root/test-plan.csv"
  printf 'case_id,round_id,origin,purpose,status\n' > "$root/round-index.csv"
  printf '%s\n' 'experiment=section43-sync-incremental-20261209' "stage=$stage" "planned_rounds=$expected" \
    "driver_flags=$flags" 'work=18000 requests; 256 bytes; burst10; 3 Workers; K0; D100ms; P95' \
    'energy_scope=first-planned-arrival-to-last-correct-Host-receipt; includes drain' \
    'excluded=setup,offline-verify,export,teardown,markers' \
    'external_meter=record before command through COMPLETE; preserve original samples and alignment' \
    'A=N/N/N; algorithm calibration=N/Y/Y; do not transfer A power as N/Y/Y power' \
    'historical_reuse=match active path,flags,input,SLO,repeat; deduplicate by original round_id' \
    'capacity=estimate only from stable continuously backlogged input windows; otherwise lower-bound' \
    'B=matched N/Y/Y; ondemand-enclave-idle is native ondemand, no experimental floor or selector' \
    'model=Sync-only frozen calibration; no Async coefficients; infeasible selects fastest measured capacity best effort' \
    'C=optional continuous 15/10/15 seconds; assign phases by planned arrival' > "$root/measurement-scope.txt"
fi
completed=0
proof=0
repeat=1
while [ "$repeat" -le "$rounds" ]; do
  order=$points
  if [ "$repeat" = 2 ]; then
    order=
    for point in $points; do order="$point $order"; done
  elif [ "$repeat" = 3 ]; then
    set -- $points
    first=$1; shift
    order="$* $first"
  fi
  for point in $order; do
    case_repeat=$repeat
    if [ "$stage" = points ]; then
      rate=${point%%:*}; rest=${point#*:}; freq=${rest%:*}; case_repeat=${rest##*:}
    else
      rate=${point%:*}; freq=${point#*:}
    fi
    interval=$(((10000000+rate/2)/rate))
    id="$purpose/rate-$rate-policy-$freq/repeat-$case_repeat/sync"
    out="$root/$id"
    check_cpus
    echo "[sync-incremental] $((completed+1))/$expected stage=$stage $id flags=$flags"
    if [ "$dry" != 1 ]; then
      sha256sum -c "$root/artifacts.sha256" > /dev/null
      if [ -n "$model" ]; then sha256sum -c "$root/model.sha256" > /dev/null; fi
      mkdir -p "$out"
      printf '%s,%s,new,%s,%s,%s,%s,%s,%s,%s\n' "$((completed+1))" "$id" "$purpose" "$rate" "$interval" "$freq" "$case_repeat" "$flags" "$out" >> "$root/test-plan.csv"
    fi
    set -- --mode sync --workers 3 --reserve-slots 0 --arrival-profile "$profile" \
      --requests 18000 --interval-us "$interval" --burst 10 --input-bytes 256 --rounds 1 \
      --cpu-freq "$freq" --calibration "$calibration" --slo-deadline-ms 100 --slo-percentile 95 \
      --dvfs-window-ms 200 --cpu-sample-ms 1000 --gap-seconds 5 --sync-marker pulse \
      --wait-diagnostics 0 --output "$out"
    if [ -n "$model" ]; then set -- "$@" --sync-model "$model" --predict-deadlines-ms 100; fi
    if [ "$dry" = 1 ]; then
      sh ./run-sign-service.sh "$@"
    else
      if sh ./run-sign-service.sh "$@" > "$out/console.log" 2>&1; then
        cat "$out/console.log"
      else
        cat "$out/console.log" >&2
        printf '%s,,new,%s,FAILED\n' "$id" "$purpose" >> "$root/round-index.csv"
        echo "Stopped; retain the failed round: $out" >&2
        exit 1
      fi
      set -- "$out"/sign-*/r1.meta
      [ "$#" = 1 ] && grep -qx 'pass=1' "$1" && grep -qx 'sync_invariants_pass=1' "$1" || {
        echo 'Missing complete-round Sync invariant evidence' >&2; exit 1;
      }
      meta=$1
      round_id=$(sed -n 's/^round_id=//p' "$meta")
      [ -n "$round_id" ] || { echo 'Missing round_id' >&2; exit 1; }
      printf '%s,%s,new,%s,COMPLETE\n' "$id" "$round_id" "$purpose" >> "$root/round-index.csv"
      if grep -qx 'sync_independent_refill_observed=1' "$meta"; then
        proof=$((proof+1))
        printf 'round_id=%s\n' "$round_id" >> "$root/refill-proof.log"
        grep '^\[sign-sync-proof\]' "${meta%.meta}.log" >> "$root/refill-proof.log"
      fi
      check_cpus
      sleep 10
    fi
    completed=$((completed+1))
  done
  repeat=$((repeat+1))
done
echo "[sync-incremental] COMPLETE stage=$stage rounds=$completed root=$root"
if [ "$dry" != 1 ] && [ "$proof" = 0 ]; then
  echo 'No original-wave independent-refill witness observed. Legacy pre-audit-v2 proof must be re-audited; never treat it as automatic evidence.'
fi
echo 'Return the whole results directory and original external-meter recording; keep training/evaluation and historical round IDs separate.'
