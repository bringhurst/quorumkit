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

# Install pytest and the wheel's dependencies. The client must come
# from the wheel, even when a developer has an editable install nearby.
UV_PROJECT_ENVIRONMENT="${work}/registry" uv sync --locked --no-dev --group test \
  --no-install-workspace --project ../..
uv build --wheel --out-dir "${work}" .

python="${work}/registry/bin/python"
uv pip install --python "${python}" --no-index "${work}"/quorumkit-*.whl
cp examples/*.py tests/*.py ../../tests/interop/raft/voters.py "${work}"

../../tests/install/guide.sh python "${work}"

# Check a consumer outside the checkout. The type checkers have their own
# environment so they can only find the client through the installed wheel.
UV_PROJECT_ENVIRONMENT="${work}/checks" uv sync --locked --only-group types --project ../..
cd "${work}"
examples=(one.py peer.py doors.py printer.py route.py readings.py last_update.py freeze.py)
checks/bin/mypy --strict --python-executable "${python}" "${examples[@]}"
checks/bin/ty check --error all --error-on-warning --python "${python}" "${examples[@]}"

"${python}" -I -Werror -m pytest --strict-markers -v

for program in one outages fees doors route readings; do
  "${python}" -I -Werror "${program}.py" | tee actual.txt
  diff -u "${program}.text" actual.txt
done

if [[ -f "${library}/../include/quorumkit/swim.h" ]]; then
  "${python}" -I -Werror printer.py | tee actual.txt
  diff -u printer.text actual.txt
fi

if [[ -f "${library}/libquorumkit_raft_peer.${suffix}" ]]; then
  # Each process opens the same voter after the previous owner exits.
  for action in save stop recover; do
    "${python}" -I -Werror last_update.py "${action}" "${work}/a"
  done | tee actual.txt
  diff -u last_update.text actual.txt

  "${python}" -I -Werror freeze.py "${work}/fees" | tee actual.txt
  diff -u freeze.text actual.txt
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
