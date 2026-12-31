#!/bin/sh
# Runs the visit journal on this computer, on a made-up flash: held visits,
# visits the broker won't take, and power cuts.
set -e
here=$(cd "$(dirname "$0")" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
${CXX:-c++} -std=c++20 -O1 -Wall -fsanitize=address,undefined -I "$here/stub" -I "$here/../../components/litterbox" \
  -o "$tmp/test" "$here/store_test.cpp"
"$tmp/test"
