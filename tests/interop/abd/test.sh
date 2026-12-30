#!/bin/bash
# Move two register disks between five callers of the same installed SDK.
set -euo pipefail

sdk=$(cd "${1:?Pass the installed Java SDK directory}" && pwd -P)
cd "$(dirname "$0")/../../.."
work=$(mktemp -d)
trap 'rm -rf "${work}"' EXIT

cmake -S tests/interop/abd -B "${work}/native" -DQuorumKit_DIR="${sdk}/lib/cmake/QuorumKit"
cmake --build "${work}/native" --parallel 2

# Put just the test driver beside the JAR on the Java class path.
class=org/quorumkit/abd/SignHandoff.class
mkdir -p "${work}/$(dirname "${class}")"
cp "api/java/build/classes/java/test/${class}" "${work}/${class}"

project=${PWD}
export UV_PROJECT_ENVIRONMENT="${work}/env"
uv sync --locked --no-dev --group test --no-install-workspace
uv build --wheel --out-dir "${work}" api/python
python="${work}/env/bin/python"
uv pip install --python "${python}" --no-index "${work}"/quorumkit-*.whl
cp tests/interop/abd/handoff.py "${work}"

export CARGO_TARGET_DIR="${work}/target"
export LIBRARY_PATH="${sdk}/lib${LIBRARY_PATH:+:${LIBRARY_PATH}}"
if [[ $(uname) == Darwin ]]; then
  export QUORUMKIT_NATIVE="${sdk}/lib/libquorumkit_native.dylib"
  export DYLD_LIBRARY_PATH="${sdk}/lib"
else
  export QUORUMKIT_NATIVE="${sdk}/lib/libquorumkit_native.so"
  export LD_LIBRARY_PATH="${sdk}/lib"
fi

# Build the writer against the unpacked crate outside the checkout.
cargo package --offline --locked --manifest-path api/rust/Cargo.toml
cargo new --offline --vcs none --bin "${work}/writer"
cp tests/interop/abd/write.rs "${work}/writer/src/main.rs"

cd "${work}"
tar -xzf target/package/quorumkit-*.crate
cargo add --offline --manifest-path writer/Cargo.toml --path quorumkit-*/
cargo build --offline --manifest-path writer/Cargo.toml

# Keep the installed wheel when running the checkout's locked pytest.
uv run --locked --no-sync --project "${project}" python -I -Werror -m pytest -qs handoff.py
