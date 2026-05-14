#!/usr/bin/env bash
#
# Builds `mycaf` and installs it into /usr/local/bin.
#
# author: andreasl
set -x

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
make -C "$script_dir"
sudo install -m 0755 "${script_dir}/build/mycaf" '/usr/local/bin/mycaf'
