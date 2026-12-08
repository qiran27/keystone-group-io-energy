#!/bin/sh
set -eu
cd "$(dirname "$0")"
root=${1:-/sign-service/phase-200-400-200}
case "$root" in /*) ;; *) echo "Expected absolute output path" >&2; exit 2 ;; esac
for freq in 375000 500000 ondemand ondemand-enclave; do
  echo "[phase] policy=$freq: 20 s each at 200, 400, 200 requests/s"
  sh ./run-sign-service.sh --mode async --workers 3 --requests 16000 \
    --arrival-profile low-high-low --interval-us 50000 --burst 10 --input-bytes 256 \
    --rounds 3 --cpu-freq "$freq" --cpu-sample-ms 1000 --gap-seconds 5 \
    --sync-marker pulse --output "$root/$freq"
  if [ "$freq" != ondemand-enclave ] && [ "${SIGN_SERVICE_DRY_RUN:-0}" != 1 ]; then sleep 10; fi
done
echo "[phase] COMPLETE"
