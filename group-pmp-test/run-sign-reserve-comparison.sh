#!/bin/sh
set -eu
cd "$(dirname "$0")"
root=${1:-/sign-service/reserve-400-fixed375}
freq=${2:-375000}
[ "$#" -le 2 ] || exit 2
case "$root" in /*) ;; *) echo 'Use an absolute output directory' >&2; exit 2 ;; esac
case "$freq" in 375000|500000|750000|1500000|max|ondemand|ondemand-enclave) ;; *) exit 2 ;; esac
run_case() {
  sh ./run-sign-service.sh --mode "$1" --reserve-slots "$2" --workers 3 \
    --requests 24000 --interval-us 25000 --burst 10 --input-bytes 256 \
    --rounds 3 --cpu-freq "$freq" --cpu-sample-ms 1000 --gap-seconds 5 \
    --sync-marker pulse --output "$root/$1-k$2"
}
gap() { [ "${SIGN_SERVICE_DRY_RUN:-0}" = 1 ] || sleep 10; }
run_case sync 0
gap
run_case async 0
gap
run_case async 1
echo "[sign-reserve] COMPLETE results=$root"
