#!/bin/bash
# Run each Java lesson and compare its output with the page a reader sees.

set -euo pipefail

#######################################
# Extract fenced code blocks from a lesson in page order.
# Arguments:
#   Fence language and Markdown file.
# Outputs:
#   Writes the contents of matching blocks to stdout.
#######################################
block() {
  awk -v lang="$1" '
    $0 == "```" lang { copying = 1; next }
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
    retry|checkpoint|cashiers|checkout) classpath+=':build/classes/java/test' ;;
    verify|notebook) classpath+=':build/classes/java/test:build/resources/test' ;;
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
# Check that a slot assignment cannot stand in for an applied sale.
# Globals:
#   WORK_DIR, JAR
# Returns:
#   Fails if the client cannot fill the role or the step driver can.
#######################################
check_receipt_type() {
  local source="${WORK_DIR}/Cashier.java"
  local classpath="${JAR}:build/classes/java/test"
  local diagnostic="${WORK_DIR}/diagnostic"
  local peer

  for peer in Client Replica; do
    cat > "${source}" <<EOF
import org.quorumkit.paxos.${peer};
import org.quorumkit.shop.Checkout;
import org.quorumkit.shop.Till;

class Cashier {
  Checkout.Submit sell(${peer}<Till, Till.Order, Till.Result> cashier) {
    return (order, time) -> cashier.submit(order);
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
      grep -q 'org.quorumkit.shop.Till.Result' "${diagnostic}"
    fi
  done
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

  cd "$(dirname "$0")"
  WORK_DIR=$(mktemp -d)
  readonly WORK_DIR
  trap 'rm -rf "${WORK_DIR}"' EXIT

  check first-order Moon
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
  if grep -qx 'QUORUMKIT_BUILD_BPCON:BOOL=ON' build/native/CMakeCache.txt; then
    check verify Check
    check notebook Notebook "${WORK_DIR}/shop"
  fi

  check checkout CounterSale
  check_receipt_type
  check restart Lunch "${WORK_DIR}/lunch"
  check cover Cover
  check printer Printer
}

main "$@"
