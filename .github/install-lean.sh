#!/bin/bash
# Install the checkout's Lean toolchain on an x86-64 Ubuntu runner.

set -euo pipefail

test -f lake-manifest.json
test -f lean-toolchain

work=$(mktemp -d "${RUNNER_TEMP}/elan.XXXXXXXX")
readonly work
trap 'rm -rf "${work}"' EXIT

# Retry temporary HTTP errors before unpacking any bytes.
readonly release='https://github.com/leanprover/elan/releases/download/v4.5.0'
readonly digest='797beeb1244d07a6887942f85b32b5c03339c5a69adbb24ffa6ca747eb6bd5e4'
curl --fail --silent --show-error --location --proto '=https' \
  --connect-timeout 15 --max-time 60 --retry 5 --retry-max-time 90 \
  --output "${work}/elan.tar.gz" \
  "${release}/elan-x86_64-unknown-linux-gnu.tar.gz"

printf '%s  %s\n' "${digest}" "${work}/elan.tar.gz" | sha256sum --check -
tar -xzf "${work}/elan.tar.gz" -C "${work}" elan-init
"${work}/elan-init" -y --default-toolchain none --no-modify-path

"${HOME}/.elan/bin/lean" --version
"${HOME}/.elan/bin/lake" --version
printf '%s\n' "${HOME}/.elan/bin" >> "${GITHUB_PATH}"
