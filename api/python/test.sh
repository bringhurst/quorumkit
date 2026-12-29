#!/bin/bash
# Run the examples against a wheel in a clean Python environment.
set -euo pipefail

library=$(cd "${1:?Pass the SDK library directory}" && pwd -P)
cd "$(dirname "$0")"
if [[ $(uname) == Darwin ]]; then
  suffix=dylib
else
  suffix=so
fi
export QUORUMKIT_NATIVE="${library}/libquorumkit_native.${suffix}"

work=$(mktemp -d)
trap 'rm -rf "${work}"' EXIT
python3 -m venv "${work}/registry"
python="${work}/registry/bin/python"

"${python}" -I -m pip wheel --no-deps --wheel-dir "${work}" .
"${python}" -I -m pip install --no-index "${work}"/quorumkit-*.whl
cp examples/*.py tests/test_*.py ../../tests/interop/raft/voters.py "${work}"

../../tests/install/guide.sh python "${work}"

cd "${work}"
"${python}" -I -Werror -m unittest discover -v

for program in one outages fees doors; do
  "${python}" -I -Werror "${program}.py" | tee actual.txt
  diff -u "${program}.text" actual.txt
done

if [[ -f "${library}/../include/quorumkit/swim.h" ]]; then
  "${python}" -I -Werror printer.py | tee actual.txt
  diff -u printer.text actual.txt
fi

if [[ -f "${library}/libquorumkit_raft_peer.${suffix}" &&
      -f "${library}/libquorumkit_transport.${suffix}" ]]; then
  "${python}" -I -Werror voters.py "${python}" -I -Werror peer.py | tee actual.txt
  diff -u peer.text actual.txt
fi

reopened=$("${python}" -I -Werror reopen.py)
printf '%s\n' "${reopened}"
[[ ${reopened} == $'Lost contact after the write\nAfter restart: Steve' ]]

correction=$("${python}" -I -Werror correction.py)
printf '%s\n' "${correction}"
[[ ${correction} == $'Alice replaced Dave\nAfter the election: Steve\nBob replaced Steve\nAfter replay: Shirley' ]]

name=$("${python}" -I -Werror sign.py)
printf 'Bob: %s\n' "${name}"
[[ ${name} == Steve ]]
