#!/bin/sh
set -eu

cd "$(dirname "$0")"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# Each lesson has one source file and the output the reader should see.
block() {
    awk -v lang="$1" '
        $0 == "```" lang { copying = 1; next }
        $0 == "```" { copying = 0 }
        copying { print }
    ' "$2"
}

check() {
    page=../website/docs/java/$1.md
    source=$work/$2.java
    shift 2

    echo "Running $page"
    block java "$page" > "$source"
    block text "$page" > "$work/expected"
    test -s "$work/expected"

    java --enable-native-access=ALL-UNNAMED -Djava.library.path=build/native \
        -cp build/libs/quorumkit-all.jar "$source" "$@" > "$work/actual"
    diff -u "$work/expected" "$work/actual"
}

check first-order Moon
check lost-leader Crash
check restart Lunch "$work/lunch"
check cover Cover
check printer Printer
