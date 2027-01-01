#!/bin/bash
# Replay a stock ZooKeeper primary's committed proposals through Lean.

set -euo pipefail

cd "$(dirname "$0")/../../.."

work=$(mktemp -d)
trap 'rm -rf "${work}"' EXIT

stock=(java -Dzookeeper.admin.enableServer=false -Dorg.slf4j.simpleLogger.defaultLogLevel=error
  -cp "$1" org.quorumkit.zab.Stock)

lake build QuorumKit.Zab.Packet
"${stock[@]}" send "${work}"
lake env lean -DwarningAsError=true --run tests/interop/zab/Stock.lean "${work}"
"${stock[@]}" check "${work}"

IFS= read -r replay < "${work}/replay"
printf '%s\n' "${replay}"
printf 'Matched four ZooKeeper transactions and three page versions\n'
