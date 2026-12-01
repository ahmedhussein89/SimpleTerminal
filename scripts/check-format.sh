#!/usr/bin/env bash
# Fails if any C++ file under src/ tests/ bench/ fuzz/ is not clang-format clean.
# Override the binary with CLANG_FORMAT=clang-format-22.
set -euo pipefail
cd "$(dirname "$0")/.."

CF="${CLANG_FORMAT:-clang-format}"
files=$(find src tests bench fuzz -type f \( -name '*.cpp' -o -name '*.hpp' -o -name '*.h' \) | sort)
[ -n "$files" ] || exit 0

# shellcheck disable=SC2086
"$CF" --dry-run --Werror $files
