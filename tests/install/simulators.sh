#!/bin/bash
# Build callers from the installed headers. The Linux package job
# mounts only the SDK and the test sources in a fresh container.
set -euo pipefail

sdk=$(cd "${1:?pass the installed SDK prefix}" && pwd -P)
tests=$(cd "$(dirname "$0")/.." && pwd -P)
work=$(mktemp -d)
trap 'rm -rf "${work}"' EXIT
cd "${work}"

if command -v python || command -v python3; then
  echo 'Run this check in an image without Python.' >&2
  exit 1
fi

# Use the same shared library for C and C++. The C++ state machines and
# typed calls use only the public headers and the simulator C ABI.
flags=(-I"${sdk}/include" -Wall -Wextra -Werror -pthread)
libs=(-L"${sdk}/lib" "-Wl,-rpath,${sdk}/lib")
for protocol in raft abd; do
  library="-lquorumkit_${protocol}_simulation"
  cc -std=c11 "${flags[@]}" "${tests}/c/${protocol}/simulation.c" "${libs[@]}" "${library}" -o "${protocol}_c"
  c++ -std=c++20 "${flags[@]}" "${tests}/cpp/${protocol}/simulation.cpp" "${libs[@]}" "${library}" -o "${protocol}_cpp"

  "./${protocol}_c"
  "./${protocol}_cpp"
  echo "${protocol}: C and C++ completed"
done

cc -std=c11 "${flags[@]}" "${tests}/c/raft/timeline.c" "${libs[@]}" -lquorumkit_raft_simulation -o timeline
./timeline
