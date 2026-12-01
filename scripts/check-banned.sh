#!/usr/bin/env bash
# Fails (exit 1, prints file:line) if src/ contains an identifier banned by CLAUDE.md.
# Plain grep, no parsing. Known limits:
#   - lines whose first non-blank text is //, /* or * are skipped (comment lines);
#     a banned word in a trailing comment or a string literal is still flagged.
#   - `enum class` is allowed; any other `class` is flagged.
#   - std::string_view is allowed (the pattern needs a non-word char after std::string).
#   - a line containing `st-allow-banned:` is skipped. Use it only where an OS/system
#     library API demands the call (CLAUDE.md exception), and say why after the marker.
set -uo pipefail
cd "$(dirname "$0")/.."

fail=0

# check <label> <ERE> [<ERE of lines to ignore>]
check() {
  local label=$1 pattern=$2 ignore=${3:-}
  local hits
  hits=$(grep -rnE --include='*.cpp' --include='*.hpp' --include='*.h' -e "$pattern" src \
    | grep -vE '^[^:]+:[0-9]+:[[:space:]]*(//|/\*|\*)' \
    | grep -vF 'st-allow-banned:')
  if [ -n "$ignore" ] && [ -n "$hits" ]; then
    hits=$(printf '%s\n' "$hits" | grep -vE "$ignore")
  fi
  if [ -n "$hits" ]; then
    printf '%s\n' "$hits" | sed "s/\$/    [banned: $label]/"
    fail=1
  fi
}

check 'new'              '(^|[^[:alnum:]_])new[[:space:]]'
check 'malloc'           '(^|[^[:alnum:]_])malloc([^[:alnum:]_]|$)'
check 'calloc'           '(^|[^[:alnum:]_])calloc([^[:alnum:]_]|$)'
check 'realloc'          '(^|[^[:alnum:]_])realloc([^[:alnum:]_]|$)'
check 'free('            '(^|[^[:alnum:]_])free[[:space:]]*\('
check 'std::vector'      'std::vector([^[:alnum:]_]|$)'
check 'std::string'      'std::string([^[:alnum:]_]|$)'
check 'std::function'    'std::function([^[:alnum:]_]|$)'
check 'std::unique_ptr'  'std::unique_ptr([^[:alnum:]_]|$)'
check 'std::shared_ptr'  'std::shared_ptr([^[:alnum:]_]|$)'
check 'std::make_unique' 'std::make_unique([^[:alnum:]_]|$)'
check 'std::map'         'std::map([^[:alnum:]_]|$)'
check 'std::thread'      'std::thread([^[:alnum:]_]|$)'
check 'std::jthread'     'std::jthread([^[:alnum:]_]|$)'
check 'virtual'          '(^|[^[:alnum:]_])virtual([^[:alnum:]_]|$)'
check 'class'            '(^|[^[:alnum:]_])class[[:space:]]' 'enum[[:space:]]+class'
check 'fmt::format('     'fmt::format[[:space:]]*\('
check 'fmt::memory_buffer' 'fmt::memory_buffer'
check 'fmt::to_string'   'fmt::to_string'
check 'spdlog'           'spdlog'

exit $fail
