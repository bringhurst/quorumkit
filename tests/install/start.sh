#!/bin/bash
# Run the README examples and replay the saved histories outside the checkout.
set -euo pipefail

sdk=$(cd "${1:?Pass the installed SDK prefix}" && pwd -P)
cd "$(dirname "$0")/../.."
repo=$(pwd -P)
work=$(mktemp -d)
trap 'rm -rf "${work}"' EXIT

# Take only the example projects. A missing header must fail here even
# if the compiler could find it in a build of the library next door.
cp -R api/cpp/examples/{raft,sharding,history} "${work}/"
(
  cd "${work}"
  for project in raft sharding history; do
    cmake -S "${project}" -B "build/${project}" -DCMAKE_PREFIX_PATH="${sdk}"
    grep -F "QuorumKit_DIR:PATH=${sdk}/" "build/${project}/CMakeCache.txt"
  done

  cmake --build build/raft --target correction_cpp
  cmake "-DPROGRAM=${work}/build/raft/correction_cpp" "-DSOURCE=${work}/raft/correction.cpp" \
    "-DPAGE=${repo}/website/docs/tutorials/first-replica.md" -P "${repo}/tests/install/guide.cmake"

  # Walk the small ring and route file 1042 through the installed library.
  cmake --build build/sharding --target check_lookup route_cpp
  build/sharding/check_lookup
  cmake "-DPROGRAM=${work}/build/sharding/route_cpp" "-DSOURCE=${work}/sharding/route.cpp" \
    "-DPAGE=${repo}/website/docs/storage/sharding.md" -P "${repo}/tests/install/guide.cmake"

  # The writer exits before either tool opens the saved observations.
  cmake --build build/history --target lost_reply election acknowledge
  cmake "-DHOST=${work}/build/history/lost_reply" "-DCHECKER=${sdk}/bin/quorumkit-check-history" \
    -P "${repo}/tests/check_lost_reply.cmake"
  cmake "-DELECTION=${work}/build/history/election" "-DCHECKER=${sdk}/bin/quorumkit-check-log" \
    -P "${repo}/tests/check_election.cmake"
  cmake "-DHOST=${work}/build/history/acknowledge" "-DCHECKER=${sdk}/bin/quorumkit-check-log" \
    -P "${repo}/tests/simulation/raft/flush.cmake"
)

# The offline fee reader uses only Python's standard library. The
# placement experiment imports the pinned revision in a new Lake project.
uv run --locked pytest tests/simulation/storage/test_guides.py::TestGuide::test_saved_results
./tests/install/lean.sh
