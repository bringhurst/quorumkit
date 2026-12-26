#!/bin/bash
# Run the shop against a wheel in a clean Python environment.
set -euo pipefail

library=$(cd "${1:?Pass the SDK library directory}" && pwd -P)
cd "$(dirname "$0")"
if [[ $(uname) == Darwin ]]; then
  export QUORUMKIT_NATIVE="${library}/libquorumkit_native.dylib"
else
  export QUORUMKIT_NATIVE="${library}/libquorumkit_native.so"
fi

work=$(mktemp -d)
trap 'rm -rf "${work}"' EXIT
python3 -m venv "${work}/shop"
python="${work}/shop/bin/python"

"${python}" -I -m pip wheel --no-deps --wheel-dir "${work}" .
"${python}" -I -m pip install --no-index "${work}"/quorumkit-*.whl
cp examples/*.py tests/test_*.py "${work}"

# Run the programs readers copy from the guides.
for pair in raft:till abd:doors; do
  guide="../../website/docs/${pair%:*}/python.md"
  program="${pair#*:}"

  awk '/^```python$/{show=1; next} /^```$/{show=0} show' "${guide}" | cmp - "examples/${program}.py"
  awk '/^```text$/{show=1; next} /^```$/{show=0} show' "${guide}" > "${work}/${program}.txt"
done

cd "${work}"
"${python}" -I -Werror -m unittest discover -v

for program in till doors; do
  "${python}" -I -Werror "${program}.py" | tee actual.txt
  diff -u "${program}.txt" actual.txt
done

reopened=$("${python}" -I -Werror reopen.py)
printf '%s\n' "${reopened}"
[[ ${reopened} == $'Lost contact after the write\nAfter restart: Steve' ]]

moon=$("${python}" -I -Werror moon.py)
printf '%s\n' "${moon}"
[[ ${moon} == $'Ada replaced Moon\nAfter the election: Steve\nBo replaced Steve\nAfter replay: Shirley' ]]

name=$("${python}" -I -Werror sign.py)
printf 'Bo: %s\n' "${name}"
[[ ${name} == Steve ]]
