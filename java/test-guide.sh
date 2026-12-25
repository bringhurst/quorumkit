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
#   WORK_DIR
# Arguments:
#   Page name, Java class name and any arguments for the program.
# Outputs:
#   Writes the page name and any differences to stdout.
# Returns:
#   Fails on missing output, a program error or a difference.
#######################################
check() {
  local page="../website/docs/java/$1.md"
  local source="${WORK_DIR}/$2.java"
  local classpath='build/libs/quorumkit-all.jar'
  if [[ "$1" == retry || "$1" == cashiers ]]; then
    classpath+=':build/classes/java/test'
  fi
  shift 2

  echo "Running ${page}"
  block java "${page}" > "${source}"
  block text "${page}" > "${WORK_DIR}/expected"
  [[ -s "${WORK_DIR}/expected" ]]

  java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
    -cp "${classpath}" "${source}" "$@" > "${WORK_DIR}/actual"
  diff -u "${WORK_DIR}/expected" "${WORK_DIR}/actual"
}

#######################################
# Give the lessons a fresh directory so the restart example owns its disk.
# Globals:
#   Sets WORK_DIR for the lessons and the exit trap.
# Arguments:
#   None
#######################################
main() {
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
  check balance Balance
  check cashiers Cashiers
  check restart Lunch "${WORK_DIR}/lunch"
  check cover Cover
  check printer Printer
}

main "$@"
