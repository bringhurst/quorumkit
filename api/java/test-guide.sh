#!/bin/bash
# Run each Java lesson and compare its output with the page a reader sees.

set -euo pipefail

#######################################
# Extract one program or its output from a lesson.
# Arguments:
#   Fence language, Markdown file and optional example number.
# Outputs:
#   Writes the contents of the matching block to stdout.
#######################################
block() {
  awk -v lang="$1" -v example="${3:-1}" '
    $0 == "```" lang { copying = (++seen == example); next }
    $0 == "```" { copying = 0 }
    copying { print }
  ' "$2"
}

#######################################
# Run a lesson against the standalone jar and compare its output.
# Globals:
#   WORK_DIR, JAR, LIBRARY
# Arguments:
#   Page name, Java class name and any arguments for the program.
# Outputs:
#   Writes the page name and any differences to stdout.
# Returns:
#   Fails on missing output, a program error or a difference.
#######################################
check() {
  local page="../../website/docs/java/$1.md"
  local source="${WORK_DIR}/$2.java"
  local classpath="${JAR}"
  case "$1" in
    retry|checkpoint|cashiers|checkout|placement|fleet|learner|move|window|review|printer-directory|verify|notebook)
      classpath+=":${EXAMPLES}"
      ;;
  esac
  shift 2

  echo "Running ${page}"
  block java "${page}" > "${source}"
  block text "${page}" > "${WORK_DIR}/expected"
  [[ -s "${WORK_DIR}/expected" ]]

  java --enable-native-access=ALL-UNNAMED "-Djava.library.path=${LIBRARY}" \
    -cp "${classpath}" "${source}" "$@" > "${WORK_DIR}/actual"
  diff -u "${WORK_DIR}/expected" "${WORK_DIR}/actual"
}

#######################################
# Run one JVM per voter and check all three local reads.
# Globals:
#   WORK_DIR, JAR, LIBRARY
#######################################
check_processes() {
  local page=../../website/docs/java/correction.md
  local source="${WORK_DIR}/RegistryPeer.java"

  block java "${page}" 2 > "${source}"
  block text "${page}" 2 > "${WORK_DIR}/expected"
  [[ -s "${WORK_DIR}/expected" ]]

  echo 'Running three JVMs over TLS'
  javac -cp "${JAR}" -d "${WORK_DIR}/voters" "${source}"

  python3 -I -Werror ../../tests/interop/raft/voters.py java --enable-native-access=ALL-UNNAMED \
    "-Djava.library.path=${LIBRARY}" -cp "${WORK_DIR}/voters:${JAR}" RegistryPeer > "${WORK_DIR}/actual"
  diff -u "${WORK_DIR}/expected" "${WORK_DIR}/actual"
}

#######################################
# Compare a trace from the standalone jar test with the guide.
# Globals:
#   WORK_DIR
# Arguments:
#   Page name and test class under org.quorumkit.
#######################################
check_trace() {
  local page="../../website/docs/java/$1.md"
  local report="build/test-results/shadedTest/TEST-org.quorumkit.$2.xml"

  echo "Checking ${page}"
  block text "${page}" > "${WORK_DIR}/expected"
  [[ -s "${WORK_DIR}/expected" ]]

  python3 -I - "${report}" > "${WORK_DIR}/actual" <<'PY'
import sys
import xml.etree.ElementTree as ET

suite = ET.parse(sys.argv[1]).getroot()
if any(suite.get(key) != '0' for key in ('skipped', 'failures', 'errors')):
    sys.exit(f'Run the full suite for {sys.argv[1]}')

sys.stdout.write(suite.findtext('system-out', ''))
PY
  diff -u "${WORK_DIR}/expected" "${WORK_DIR}/actual"
}

#######################################
# Check that a slot assignment cannot stand in for an applied charge.
# Globals:
#   WORK_DIR, JAR
# Returns:
#   Fails if the client cannot fill the role or the step driver can.
#######################################
check_receipt_type() {
  local source="${WORK_DIR}/Cashier.java"
  local classpath="${JAR}:${EXAMPLES}"
  local diagnostic="${WORK_DIR}/diagnostic"
  local peer

  for peer in Client Replica; do
    cat > "${source}" <<EOF
import org.quorumkit.paxos.${peer};
import org.quorumkit.registry.Checkout;
import org.quorumkit.registry.Till;

class Cashier {
  Checkout.Submit charge(${peer}<Till, Till.Request, Till.Result> cashier) {
    return (request, time) -> cashier.submit(request);
  }
}
EOF

    if [[ "${peer}" == Client ]]; then
      javac -proc:none -cp "${classpath}" "${source}"
    elif javac -proc:none -XDrawDiagnostics -cp "${classpath}" "${source}" 2> "${diagnostic}"; then
      echo 'The compiler accepted a pending slot as a receipt' >&2
      return 1
    else
      grep -q 'org.quorumkit.paxos.Step' "${diagnostic}"
      grep -q 'org.quorumkit.registry.Till.Result' "${diagnostic}"
    fi
  done
}

#######################################
# Only the ledger takes a name. Inventory counts blank forms.
# Globals:
#   WORK_DIR, JAR
# Returns:
#   Fails if the compiler accepts a name in inventory or refuses it in the ledger.
#######################################
check_group_type() {
  local source="${WORK_DIR}/CorrectionType.java"
  local diagnostic="${WORK_DIR}/group-diagnostic"
  local group

  for group in ledger inventory; do
    cat > "${source}" <<EOF
import org.quorumkit.raft.Replica;

class CorrectionType {
  void correct(Replica<String, String, String> ledger, Replica<Long, Long, Long> inventory)
      throws InterruptedException {
    ${group}.submit("Steve");
  }
}
EOF

    if [[ "${group}" == ledger ]]; then
      javac -proc:none -cp "${JAR}" "${source}"
    elif javac -proc:none -XDrawDiagnostics -Xdiags:compact -cp "${JAR}" "${source}" \
        2> "${diagnostic}"; then
      echo 'The compiler accepted Steve as an inventory count' >&2
      return 1
    else
      grep -Fq 'compiler.misc.inconvertible.types: java.lang.String, java.lang.Long' "${diagnostic}"
    fi
  done
}

enabled() {
  grep -qx "QUORUMKIT_BUILD_$1:BOOL=ON" build/native/CMakeCache.txt
}

#######################################
# Give the lessons a fresh directory so the restart example owns its disk.
# Globals:
#   Sets WORK_DIR for the lessons and the exit trap, JAR and LIBRARY for Java.
# Arguments:
#   Optional SDK directory from the same Java build.
#######################################
main() {
  if [[ $# -gt 0 ]]; then
    local sdk
    sdk=$(cd "$1" && pwd -P)
    readonly JAR="${sdk}/quorumkit-all.jar"
    readonly LIBRARY="${sdk}/lib"
  else
    readonly JAR=build/libs/quorumkit-all.jar
    readonly LIBRARY=build/native
  fi

  readonly EXAMPLES="${JAR%/*}/quorumkit-examples.jar"
  cd "$(dirname "$0")"
  WORK_DIR=$(mktemp -d)
  readonly WORK_DIR
  trap 'rm -rf "${WORK_DIR}"' EXIT

  check correction Correction
  if enabled TRANSPORT; then
    check_processes
  fi

  if enabled SWIM; then
    check probe Probe
    check printer-directory Printers
    check_trace power-cut registry.ProbeFleetTest

    if enabled TRANSPORT; then
      check_trace reuse-port transport.AddressTest
    fi
  fi

  check ../storage/sharding Route
  check ../storage/readings Readings
  check lost-leader Crash
  check two-tills Tills
  check sign Sign
  check writers Writers
  check doors Doors
  check lost-receipt Receipt
  check retry Copy
  check checkpoint SavedTill
  check balance Balance
  check cashiers Cashiers
  check grid Grid
  check fast Race
  check ring Drawing
  if enabled BPCON; then
    check verify Check
    check notebook Notebook "${WORK_DIR}/caption"
  fi

  check checkout CertifiedCopy
  check_receipt_type
  check restart Lunch "${WORK_DIR}/lunch"
  check snapshot-age Alarm
  check membership Voters
  check groups Groups
  check placement Drain
  check fleet Survey
  check learner Learner "${WORK_DIR}"
  check move Move
  check window Window "${WORK_DIR}"
  mkdir "${WORK_DIR}/review"
  check review Review "${WORK_DIR}/review"
  check_group_type
  check cover Cover
  check printer Printer
}

main "$@"
