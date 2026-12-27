#!/bin/bash
# Run the five Raft guides in mixed groups against a moved SDK.
set -euo pipefail

sdk=$(cd "${1:?Pass the installed Java SDK directory}" && pwd -P)
consumer=$(cd "${2:?Pass the tests/install build directory}" && pwd -P)
cd "$(dirname "$0")/../../.."
work=$(mktemp -d)
trap 'rm -rf "${work}"' EXIT

# Compile the guide against the standalone JAR.
awk '/^```java$/ { print_code = (++example == 2); next }
     /^```$/ { print_code = 0 }
     print_code' website/docs/java/first-order.md > "${work}/MoonPeer.java"
javac -proc:none -cp "${sdk}/quorumkit-all.jar" "${work}/MoonPeer.java"

python3 -m venv "${work}/env"
python="${work}/env/bin/python"
"${python}" -I -m pip wheel --no-deps --wheel-dir "${work}" api/python
"${python}" -I -m pip install --no-index "${work}"/quorumkit-*.whl
cp api/python/examples/{peer,voters}.py tests/interop/raft/mixed.py "${work}"

export LIBRARY_PATH="${sdk}/lib${LIBRARY_PATH:+:${LIBRARY_PATH}}"
if [[ $(uname) == Darwin ]]; then
  export QUORUMKIT_NATIVE="${sdk}/lib/libquorumkit_native.dylib"
  export DYLD_LIBRARY_PATH="${sdk}/lib"
else
  export QUORUMKIT_NATIVE="${sdk}/lib/libquorumkit_native.so"
  export LD_LIBRARY_PATH="${sdk}/lib"
fi

# Build the voter outside the checkout from the packaged crate.
export CARGO_TARGET_DIR="${work}/target"
cargo package --offline --locked --manifest-path api/rust/Cargo.toml --features raft-peer
cd "${work}"
tar -xzf target/package/quorumkit-*.crate
cargo build --offline --locked --manifest-path quorumkit-*/Cargo.toml \
  --example peer --features raft-peer

"${python}" -Es -Werror mixed.py "${sdk}" "${consumer}"
