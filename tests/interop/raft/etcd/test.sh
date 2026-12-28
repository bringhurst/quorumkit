#!/bin/bash
# Rebuild a stock etcd log and start the voter with its old database.

set -euo pipefail

cd "$(dirname "$0")/../../../.."
lake build QuorumKit.Raft.Replica

# Keep Go from picking up Lean's clang on the path set by Lake.
CGO_ENABLED=0 lake env go -C tests/interop/raft/etcd test -mod=readonly -count=1 -timeout=2m -v
