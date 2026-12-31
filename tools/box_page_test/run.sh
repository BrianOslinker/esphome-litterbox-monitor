#!/bin/sh
# The status page: its JSON, then what the page makes of it.
set -e
here=$(cd "$(dirname "$0")" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
${CXX:-c++} -std=c++20 -Wall -I "$here"/../.. -o "$tmp/test" "$here"/status_json_test.cpp
"$tmp/test"
node "$here"/logic.test.js
