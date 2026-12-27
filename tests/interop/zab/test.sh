#!/bin/bash
# Pass complete Jute records between Apache ZooKeeper and the Lean rules.

set -euo pipefail

cd "$(dirname "$0")/../../.."

work="$(mktemp -d)"
trap 'rm -rf "${work}"' EXIT

lake build QuorumKit.Zab.Packet
java -cp "$1" org.quorumkit.zab.Exchange send "${work}"
lake env lean -DwarningAsError=true --run tests/interop/zab/Exchange.lean "${work}"
java -cp "$1" org.quorumkit.zab.Exchange check "${work}"

for edit in 1 2; do
  cmp "${work}/proposal${edit}" "${work}/issued${edit}"
  cmp "${work}/ack${edit}" "${work}/reply${edit}"
  cmp "${work}/commit${edit}" "${work}/committed${edit}"
done
