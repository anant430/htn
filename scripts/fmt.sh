#!/usr/bin/env bash
# Format every source file with the repo's .clang-format. CI checks the same
# set with --dry-run --Werror, so run this before pushing.
set -euo pipefail

CF="${CLANG_FORMAT:-clang-format}"
command -v "$CF" >/dev/null || {
    echo "clang-format not found. Install it, or set CLANG_FORMAT=clang-format-18"
    exit 127; }

find src include tests bench -type f \( -name '*.c' -o -name '*.h' \) \
    -not -path '*/vendor/*' -print0 \
    | xargs -0 -r "$CF" -i

echo "OK: formatted src/, include/, tests/, bench/"
