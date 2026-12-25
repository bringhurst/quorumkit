#!/bin/bash
# Run the Rust sign from a separate crate using the installed C library.
set -euo pipefail

library=$(cd "${1:?Pass the SDK library directory}" && pwd -P)
cd "$(dirname "$0")"

export LIBRARY_PATH="${library}${LIBRARY_PATH:+:${LIBRARY_PATH}}"
if [[ $(uname) == Darwin ]]; then
  test -f "${library}/libquorumkit_native.dylib"
  export DYLD_LIBRARY_PATH="${library}${DYLD_LIBRARY_PATH:+:${DYLD_LIBRARY_PATH}}"
else
  test -f "${library}/libquorumkit_native.so"
  export LD_LIBRARY_PATH="${library}${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}"
fi

work=$(mktemp -d)
trap 'rm -rf "${work}"' EXIT
export CARGO_TARGET_DIR="${work}/target"

cargo fmt --check
cargo clippy --offline --locked --all-targets -- -D warnings
RUSTDOCFLAGS='-D warnings' cargo doc --offline --locked --no-deps
cargo test --offline --locked
cargo package --offline --locked

# Unpack the archive so the example cannot find a missing file in the checkout.
cd "${work}"
tar -xzf target/package/quorumkit-*.crate
cargo new --offline --vcs none --bin shop
cp quorumkit-*/examples/sign.rs shop/src/main.rs

cd shop
cargo add --offline --path ../quorumkit-*/
name=$(cargo run --offline --quiet)
printf 'Bo: %s\n' "${name}"
[[ ${name} == Steve ]]
