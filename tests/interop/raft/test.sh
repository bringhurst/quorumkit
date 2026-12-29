#!/bin/bash
# Run the five Raft guides and change live voter lists against a moved SDK.
set -euo pipefail

sdk=$(cd "${1:?Pass the installed Java SDK directory}" && pwd -P)
consumer=$(cd "${2:?Pass the tests/install build directory}" && pwd -P)
cd "$(dirname "$0")/../../.."
work=$(mktemp -d)
trap 'rm -rf "${work}"' EXIT

cmake -S tests/interop/raft -B "${work}/native" -DQuorumKit_DIR="${sdk}/lib/cmake/QuorumKit"
cmake --build "${work}/native" --parallel 2

# Run the voter changes and the guide against the standalone JAR.
class=org/quorumkit/raft/Resize.class
mkdir -p "${work}/$(dirname "${class}")"
cp "api/java/build/classes/java/test/${class}" "${work}/${class}"

awk '/^```java$/ { print_code = (++example == 2); next }
     /^```$/ { print_code = 0 }
     print_code' website/docs/java/first-order.md > "${work}/RegistryPeer.java"
javac -proc:none -cp "${sdk}/quorumkit-all.jar" "${work}/RegistryPeer.java"

UV_PROJECT_ENVIRONMENT="${work}/env" uv sync --locked --no-dev --no-install-workspace
uv build --wheel --out-dir "${work}" api/python
python="${work}/env/bin/python"
uv pip install --python "${python}" --no-index "${work}"/quorumkit-*.whl
cp api/python/examples/peer.py tests/interop/raft/{grow,mixed,records,resize,voters}.py "${work}"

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
cargo new --offline --vcs none --bin "${work}/resize"
cp tests/interop/raft/resize.rs "${work}/resize/src/main.rs"

cd "${work}"
tar -xzf target/package/quorumkit-*.crate
cargo build --offline --locked --manifest-path quorumkit-*/Cargo.toml \
  --example peer --features raft-peer

cargo add --offline --manifest-path resize/Cargo.toml --path quorumkit-*/ --features raft-peer
cargo build --offline --manifest-path resize/Cargo.toml

"${python}" -Es -Werror mixed.py "${sdk}" "${consumer}"
"${python}" -Es -Werror grow.py "${sdk}"
