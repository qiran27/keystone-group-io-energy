#!/bin/sh
set -eu
cd "$(dirname "$0")"
dest=deploy-client
mkdir -p "$dest/network/vendor/h11" "$dest/network/vendor/h11-0.16.0.dist-info/licenses"
cp run-sign-network-client.sh "$dest/"
cp network/CLIENT.md "$dest/README.md"
cp network/WEB_EXPERIMENTS.md "$dest/WEB_EXPERIMENTS.md"
cp network/client.py network/common.py "$dest/network/"
cp network/vendor/h11/*.py "$dest/network/vendor/h11/"
cp network/vendor/h11-0.16.0.dist-info/licenses/LICENSE.txt \
  "$dest/network/vendor/h11-0.16.0.dist-info/licenses/"
chmod +x "$dest/run-sign-network-client.sh"
(
  cd "$dest"
  sha256sum run-sign-network-client.sh README.md WEB_EXPERIMENTS.md network/client.py network/common.py \
    network/vendor/h11/*.py network/vendor/h11-0.16.0.dist-info/licenses/LICENSE.txt \
    > SHA256SUMS
  sha256sum -c SHA256SUMS
)
echo "Ubuntu x86_64 client ready: $(pwd)/$dest"
