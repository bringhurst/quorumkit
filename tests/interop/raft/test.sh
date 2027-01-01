#!/bin/bash
# Replay two fees, run the five Raft guides and change live voter lists against a moved SDK.
set -euo pipefail

sdk=$(cd "${1:?Pass the installed Java SDK directory}" && pwd -P)
consumer=$(cd "${2:?Pass the tests/install build directory}" && pwd -P)
cd "$(dirname "$0")/../../.."
work=$(mktemp -d)
trap 'rm -rf "${work}"' EXIT

cmake -S tests/interop/raft -B "${work}/native" -DQuorumKit_DIR="${sdk}/lib/cmake/QuorumKit"
cmake --build "${work}/native" --parallel 2

# Run the replay, voter changes and guide against the standalone JAR.
package=org/quorumkit/raft
mkdir -p "${work}/${package}"
cp "api/java/build/classes/java/test/${package}/"{Resize,FeeReplay}.class "${work}/${package}/"

awk '/^```java$/ { print_code = (++example == 2); next }
     /^```$/ { print_code = 0 }
     print_code' website/docs/java/correction.md > "${work}/RegistryPeer.java"
javac -proc:none -Xlint:all -Werror -cp "${sdk}/quorumkit-all.jar" -d "${work}" \
  "${work}/RegistryPeer.java" tests/interop/raft/BackupBook.java

checks=(test_fee_replay.py installed.py backup_pairs.py)
if [[ ${QUORUMKIT_TEST_BACKUP:-OFF} == ON ]]; then
  export QUORUMKIT_RECOVERY_CLIENT="${work}/client"
  cmake -S api/cpp/examples/raft -B "$QUORUMKIT_RECOVERY_CLIENT" -DQuorumKit_DIR="${sdk}/lib/cmake/QuorumKit"
  cmake --build "$QUORUMKIT_RECOVERY_CLIENT" --target book_cpp handoff_cpp --parallel 2
  cp tests/interop/raft/recovery_guide.py website/docs/raft/recover-book.md "${work}"
  checks+=(recovery_guide.py)

  export QUORUMKIT_ARCHIVE_WORKER="$PWD/api/java/build/native/backup_exchange"
  export QUORUMKIT_SEED_FIXTURE="$PWD/api/java/build/native/seed_exchange"
  test -x "$QUORUMKIT_ARCHIVE_WORKER"
  test -x "$QUORUMKIT_SEED_FIXTURE"
fi

project=${PWD}
export UV_PROJECT_ENVIRONMENT="${work}/env"
uv sync --locked --no-dev --group test --no-install-workspace
uv build --wheel --out-dir "${work}" api/python
python="${work}/env/bin/python"
uv pip install --python "${python}" --no-index "${work}"/quorumkit-*.whl
cp api/python/examples/peer.py tests/interop/raft/{grow,installed,mixed,records,resize,voters,test_fee_replay}.py "${work}"
cp tests/interop/raft/{backup_client,backup_pairs,recovery}.py "${work}"
cp tests/interop/raft/fees.case "${work}"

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
mkdir "${work}/resize/src/bin"
cp tests/interop/raft/{fees,backup}.rs "${work}/resize/src/bin/"

cd "${work}"
tar -xzf target/package/quorumkit-*.crate
cargo build --offline --locked --manifest-path quorumkit-*/Cargo.toml \
  --example peer --features raft-peer

cargo add --offline --manifest-path resize/Cargo.toml --path quorumkit-*/ --features raft-peer
cargo build --offline --manifest-path resize/Cargo.toml

# Compare each application callback and reply in order. The one-millisecond
# quorum read must time out with a packet still on the wire at the crash.
./native/fees_c > c.events
./native/fees_cpp > cpp.events
./target/debug/fees > rust.events
java --enable-native-access=ALL-UNNAMED -Djava.library.path="${sdk}/lib" \
  -cp ".:${sdk}/quorumkit-all.jar" org.quorumkit.raft.FeeReplay java.events

# Keep the installed wheel and give pytest only the copied clients and recordings.
export QUORUMKIT_CONSUMER="${consumer}"
uv run --locked --no-sync --project "${project}" python -I -Werror -m pytest -qs \
  "${checks[@]}"
