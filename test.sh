#!/bin/sh
set -eu

cd "$(dirname "$0")"
lake build

out=.lake/build/smoke
core=.lake/build/lib/libquorumkit_QuorumKit.a
lean_prefix=$(lean --print-prefix)
leanc="$lean_prefix/bin/leanc"
mkdir -p "$out"

# Use the host headers to compile the callers and Lean's driver to link the runtime.
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -Icpp/include -isystem "$lean_prefix/include" \
  -c cpp/quorumkit.c -o "$out/quorumkit.o"
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -Icpp/include -c tests/vote_smoke.c -o "$out/vote_c.o"
"$leanc" "$out/vote_c.o" "$out/quorumkit.o" "$core" -o "$out/vote_c"

"${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -Icpp/include -c tests/vote_smoke.cpp -o "$out/vote_cpp.o"
"$leanc" "$out/vote_cpp.o" "$out/quorumkit.o" "$core" -o "$out/vote_cpp"

"$out/vote_c"
"$out/vote_cpp"
printf '%s\n' 'QuorumKit C and C++ smoke tests passed.'
