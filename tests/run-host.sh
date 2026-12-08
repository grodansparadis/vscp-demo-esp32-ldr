#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT
"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -I main main/light.c tests/test_light.c -o "$tmp/light"
"$tmp/light"
python3 tests/test_mdf.py
python3 tests/test_link.py
