#!/bin/bash
# Build a downstream Lake project at the exact commit under review.
set -euo pipefail

cd "$(dirname "$0")/../.."
if [[ $(git rev-parse --is-shallow-repository) == true ]]; then
  echo 'Lake needs the commit history. Run git fetch --unshallow first.' >&2
  exit 1
fi

repo=$(pwd -P)
rev=$(git rev-parse HEAD)
work=$(mktemp -d)
trap 'rm -rf "${work}"' EXIT

# Extract the client's proof and expected measurement from the guide.
# The compiler sees only the new project and its pinned dependency.
awk -v dir="${work}" '
  /^```lean$/ { file = (++seen == 1 ? "Check.lean" : "Audit.lean"); next }
  /^```text$/ { file = "expected"; next }
  /^```$/ { file = "" }
  file { print > (dir "/" file) }
' website/docs/storage/stores.md

grep -q '^theorem same_correction ' "${work}/Audit.lean"
cp lean-toolchain "${work}"
cd "${work}"
unset LEAN_PATH LEAN_SRC_PATH
cat > lakefile.toml <<EOF
name = "registry"
moreLeanArgs = ["-DwarningAsError=true"]

[[require]]
name = "quorumkit"
git = "file://${repo}"
rev = "${rev}"

[[lean_lib]]
name = "Audit"
EOF

lake update
kit=.lake/packages/quorumkit
test "$(git -C "${kit}" rev-parse HEAD)" = "${rev}"
lake build Audit

# A legal writer can rank last. Two disks on host 1 still fail the rule.
lake env lean -DwarningAsError=true Check.lean > decisions
grep -Fx 'Except.ok [10, 12, 13]' decisions
grep -Fx 'Except.error (QuorumKit.Placement.Violation.sharedHost 10 11 1)' decisions
grep -Fx 'Except.ok [13, 11, 12]' decisions

cp "${kit}/lean/examples/placement/Stores.lean" .
lake env lean -DwarningAsError=true --run Stores.lean > actual
diff -u expected actual
