#!/bin/bash
# Build a downstream Lake project at the given revision or the current commit.
set -euo pipefail

cd "$(dirname "$0")/../.."
if [[ $(git rev-parse --is-shallow-repository) == true ]]; then
  echo 'Lake needs the commit history. Run git fetch --unshallow first.' >&2
  exit 1
fi

repo=$(pwd -P)
rev=$(git rev-parse --verify --end-of-options "${1:-HEAD}^{commit}")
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

# Check a downstream proof about the same five maps the C++ caller walks.
lake build QuorumKit.Sharding.History.Index
cp "${kit}/lean/examples/sharding/Lookup.lean" .
lake env lean -DwarningAsError=true --run Lookup.lean > lookup
grep -Fx 'All keys and ranges agree on five maps.' lookup

# The archive client proves the retry result for every later idle cut.
# Run the two possible outcomes of a crash during manifest replacement.
lake build QuorumKit.SegmentedLog.History.Synced
cp "${kit}/lean/examples/segmented-log/Archive.lean" .
lake env lean -DwarningAsError=true --run Archive.lean > archive
grep -Fx 'snapshot 1: applied 2, request 42 at (7, 1)' archive
grep -Fx 'snapshot 2: applied 2, request 42 at (7, 1)' archive
