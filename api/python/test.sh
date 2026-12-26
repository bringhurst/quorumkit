#!/bin/bash
# Run the shop against a wheel in a clean Python environment.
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
python3 -m venv "${work}/shop"
python="${work}/shop/bin/python"

"${python}" -I -m pip wheel --no-deps --wheel-dir "${work}" .
"${python}" -I -m pip install --no-index "${work}"/quorumkit-*.whl
cp examples/*.py tests/test_*.py "${work}"

# Run the programs readers copy from the guides.
for lesson in raft/python:one:1 raft/python:peer:2 raft/python-replay:till:1 abd/python:doors:1; do
  IFS=: read -r page program number <<< "${lesson}"
  guide="../../website/docs/${page}.md"

  for lang in python text; do
    awk -v lang="${lang}" -v example="${number}" '
      $0 == "```" lang { show = (++seen == example); next }
      $0 == "```" { show = 0 }
      show { print }
    ' "${guide}" > "${work}/${program}.${lang}"
  done

  cmp "${work}/${program}.python" "examples/${program}.py"
  [[ -s "${work}/${program}.text" ]]
done

cd "${work}"
"${python}" -I -Werror -m unittest discover -v

for program in one till doors; do
  "${python}" -I -Werror "${program}.py" | tee actual.txt
  diff -u "${program}.text" actual.txt
done

if [[ -f "${library}/libquorumkit_raft_peer.${suffix}" ]]; then
  # The voter imports shop_pipes.py from this temporary directory.
  "${python}" -I -Werror cluster.py "${python}" -E -s -Werror peer.py | tee actual.txt
  diff -u peer.text actual.txt
fi

reopened=$("${python}" -I -Werror reopen.py)
printf '%s\n' "${reopened}"
[[ ${reopened} == $'Lost contact after the write\nAfter restart: Steve' ]]

moon=$("${python}" -I -Werror moon.py)
printf '%s\n' "${moon}"
[[ ${moon} == $'Ada replaced Moon\nAfter the election: Steve\nBo replaced Steve\nAfter replay: Shirley' ]]

name=$("${python}" -I -Werror sign.py)
printf 'Bo: %s\n' "${name}"
[[ ${name} == Steve ]]
