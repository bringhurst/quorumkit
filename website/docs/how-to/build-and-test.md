# Build and test

Install [Elan](https://github.com/leanprover/elan) and a native C and C++20
compiler. Elan uses the Lean version in `lean-toolchain`.

```sh
./test.sh
```

This builds the Lean core, rechecks its compiled declarations, checks their
axioms, and runs the native smoke tests.

Install CMake 3.24 or newer and protobuf with `protoc` to build the braft
adapter and run the deterministic driver tests.

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

Run `ctest --test-dir build -L simulation` for the simulator seeds. Run
`./build/quorumkit_driver_simulation <seed>` to reproduce a run.

Set `QUORUMKIT_BUILD_BRPC=ON` to locate brpc through `pkg-config`. A parent
CMake build can provide `brpc::brpc` directly.

To run the mixed-engine tests, configure Northguard with
`-DQUORUMKIT_SOURCE_DIR=/path/to/quorumkit`. Build the `test_quorumkit_*`
targets and run `ctest --test-dir <northguard-build> -L quorumkit`.
