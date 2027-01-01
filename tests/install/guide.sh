#!/bin/bash
# Match the Python and Rust programs to the guides. Save each program's
# expected output for the wheel and crate tests.
set -euo pipefail

language=${1:?Pass python or rust}
work=${2:?Pass the test directory}
lessons=(
  "raft/${language}:one:1" "raft/${language}:peer:2"
  "raft/${language}:outages:3" "raft/${language}-replay:fees:1"
  "abd/${language}:doors:1" "swim/${language}:printer:1"
  "storage/sharding:route:1" "storage/readings:readings:1"
)

case "${language}" in
  python)
    extension=py
    lessons+=("raft/last-update:last_update:1" "raft/freeze:freeze:1")
    ;;
  rust) extension=rs ;;
  *) exit 2 ;;
esac

cd "$(dirname "$0")/../.."
for lesson in "${lessons[@]}"; do
  IFS=: read -r page program number <<< "${lesson}"
  guide="website/docs/${page}.md"

  for lang in "${language}" text; do
    awk -v lang="${lang}" -v example="${number}" '
      $0 == "```" lang { show = (++seen == example); next }
      $0 == "```" { show = 0 }
      show { print }
    ' "${guide}" > "${work}/${program}.${lang}"
  done

  cmp "${work}/${program}.${language}" "api/${language}/examples/${program}.${extension}"
  [[ -s "${work}/${program}.text" ]]
done
