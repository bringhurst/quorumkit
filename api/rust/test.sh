#!/bin/bash
# Run the registry from a packaged crate and installed SDK.
set -euo pipefail

library=$(cd "${1:?Pass the SDK library directory}" && pwd -P)
cd "$(dirname "$0")"

export LIBRARY_PATH="${library}${LIBRARY_PATH:+:${LIBRARY_PATH}}"
if [[ $(uname) == Darwin ]]; then
  suffix=dylib
  export DYLD_LIBRARY_PATH="${library}${DYLD_LIBRARY_PATH:+:${DYLD_LIBRARY_PATH}}"
else
  suffix=so
  export LD_LIBRARY_PATH="${library}${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}"
fi

test -f "${library}/libquorumkit_native.${suffix}"
peer="${library}/libquorumkit_raft_peer.${suffix}"
swim="${library}/../include/quorumkit/swim.h"

features=''
if [[ -f "${peer}" ]]; then
  features=raft-peer
fi

if [[ -f "${swim}" ]]; then
  features="${features:+${features},}swim"
fi

work=$(mktemp -d)
trap 'rm -rf "${work}"' EXIT
export CARGO_TARGET_DIR="${work}/target"

../../tests/install/guide.sh rust "${work}"
if [[ -f "${peer}" && -f "${library}/libquorumkit_transport.${suffix}" ]]; then
  cp ../../tests/interop/raft/voters.py "${work}"
fi

cargo fmt --check
cargo clippy --offline --locked --all-targets --features "${features}" -- -D warnings
RUSTDOCFLAGS='-D warnings' cargo doc --offline --locked --no-deps --features "${features}"
cargo test --offline --locked --features "${features}"
cargo package --offline --locked --features "${features}"

# Unpack the archive so the example cannot find a missing file in the checkout.
cd "${work}"
tar -xzf target/package/quorumkit-*.crate
cargo new --offline --vcs none --bin registry
mkdir registry/src/bin
cp quorumkit-*/examples/{one,outages,fees,sign,doors,reopen,route,readings}.rs registry/src/bin/

cd registry
cargo add --offline --path ../quorumkit-*/
for program in one outages fees doors route readings; do
  cargo run --offline --quiet --bin "${program}" | tee actual.txt
  diff -u "../${program}.text" actual.txt
done

if [[ -f "${swim}" ]]; then
  cp ../quorumkit-*/examples/printer.rs src/bin/
  cargo run --offline --quiet --bin printer --features quorumkit/swim | tee actual.txt
  diff -u ../printer.text actual.txt
fi

if [[ -f "${peer}" ]]; then
  cp ../quorumkit-*/examples/peer.rs src/bin/
  cargo build --offline --quiet --bin peer --features quorumkit/raft-peer

  if [[ -f ../voters.py ]]; then
    python3 -I -Werror ../voters.py ../target/debug/peer | tee actual.txt
    diff -u ../peer.text actual.txt
  fi
fi

reopened=$(cargo run --offline --quiet --bin reopen)
printf '%s\n' "${reopened}"
[[ ${reopened} == $'Lost contact after the write\nAfter restart: Steve' ]]

name=$(cargo run --offline --quiet --bin sign)
printf 'Bob: %s\n' "${name}"
[[ ${name} == Steve ]]
