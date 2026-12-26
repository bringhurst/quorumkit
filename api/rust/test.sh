#!/bin/bash
# Build the Raft till and ABD sign from a packaged crate and installed SDK.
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

# Run exactly the program a reader copies from the Raft guide.
guide=../../website/docs/raft/rust.md
awk '/^```rust$/{show=1; next} /^```$/{show=0} show' "${guide}" | cmp - examples/till.rs
awk '/^```text$/{show=1; next} /^```$/{show=0} show' "${guide}" > "${work}/till.txt"

cargo fmt --check
cargo clippy --offline --locked --all-targets -- -D warnings
RUSTDOCFLAGS='-D warnings' cargo doc --offline --locked --no-deps
cargo test --offline --locked
cargo package --offline --locked

# Unpack the archive so the example cannot find a missing file in the checkout.
cd "${work}"
tar -xzf target/package/quorumkit-*.crate
cargo new --offline --vcs none --bin shop
cp quorumkit-*/examples/till.rs shop/src/main.rs
mkdir shop/src/bin
cp quorumkit-*/examples/sign.rs shop/src/bin/

cd shop
cargo add --offline --path ../quorumkit-*/
cargo run --offline --quiet --bin shop | tee actual.txt
diff -u ../till.txt actual.txt

name=$(cargo run --offline --quiet --bin sign)
printf 'Bo: %s\n' "${name}"
[[ ${name} == Steve ]]
