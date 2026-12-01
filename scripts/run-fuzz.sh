#!/usr/bin/env bash
# Builds the linux-clang-fuzz preset and fuzzes the VT parser for N seconds (default 60).
# Crash artifacts go to build/fuzz-artifacts/; the scratch corpus lives outside the repo.
# Override the compiler with CXX=clang++-22. Exits non-zero on a crash.
set -euo pipefail
cd "$(dirname "$0")/.."

secs="${1:-60}"
cxx_args=()
[ -z "${CXX:-}" ] || cxx_args=("-DCMAKE_CXX_COMPILER=$CXX")

cmake --preset linux-clang-fuzz "${cxx_args[@]}"
cmake --build --preset linux-clang-fuzz --target st_vt_parser_fuzz

work="$(mktemp -d "${TMPDIR:-/tmp}/st-fuzz.XXXXXX")"
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/corpus" build/fuzz-artifacts
cp fuzz/corpus/vt_parser/* "$work/corpus/"

build/linux-clang-fuzz/fuzz/st_vt_parser_fuzz \
  -max_total_time="$secs" -rss_limit_mb=2048 \
  -artifact_prefix=build/fuzz-artifacts/ \
  "$work/corpus"
