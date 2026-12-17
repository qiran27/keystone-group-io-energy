#!/bin/sh
set -eu
cd "$(dirname "$0")"
case "$(uname -m)" in x86_64|amd64) ;; *) echo 'This launcher is for the Ubuntu x86_64 CLIENT, not the RISC-V board' >&2; exit 2 ;; esac
command -v python3 >/dev/null
python3 -c 'import cryptography; from cryptography.hazmat.primitives.asymmetric import ec'
export PYTHONDONTWRITEBYTECODE=1
exec python3 network/client.py "$@"
