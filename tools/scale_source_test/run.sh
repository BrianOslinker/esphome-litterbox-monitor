#!/bin/sh
# The capture a calibration is made from.
set -e
here=$(cd "$(dirname "$0")" && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
${CXX:-c++} -std=c++20 -Wall -I "$here"/../.. -o "$tmp/test" "$here"/capture_test.cpp
"$tmp/test"