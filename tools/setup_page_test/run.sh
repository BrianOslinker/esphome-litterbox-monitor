#!/bin/sh
# The setup page: the box's judgement, the calculations, the page against a pretend box.
set -e
here=$(cd "$(dirname "$0")" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
${CXX:-c++} -std=c++20 -Wall -I "$here"/../.. -o "$tmp/test" "$here"/setup_page_test.cpp
"$tmp/test"
node "$here"/logic.test.js
node "$here"/flows.test.js
