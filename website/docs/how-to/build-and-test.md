# Build and test

Install [Elan](https://github.com/leanprover/elan), CMake 3.24 or newer, and
native C and C++20 compilers. Elan uses the Lean version in `lean-toolchain`.

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

Use `./test.sh` to run the proof audit and native smoke tests directly.
The audit allows `propext`, `Classical.choice`, and `Quot.sound`.

See [Compatibility adapters](/compat/braft/) for adapter build and test commands.
