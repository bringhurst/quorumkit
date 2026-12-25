#!/bin/bash
# Run the sign against a wheel in a clean Python environment.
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
cp examples/sign.py tests/test_sign.py "${work}"

cd "${work}"
"${python}" -I -Werror -m unittest discover -v
name=$("${python}" -I -Werror sign.py)
printf 'Bo: %s\n' "${name}"
[[ ${name} == Steve ]]
