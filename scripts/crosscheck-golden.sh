#!/usr/bin/env bash
# Manual authoring aid, not part of the build or CI: compares the golden dumps
# (tests/golden/*.txt) with what tmux shows for the same recorded bytes, so the
# expected output is not just "whatever our terminal printed". tmux is an
# independent VT implementation, but it has quirks of its own: every difference
# has to be judged by hand (see the comments in the manifest of
# tests/golden_test.cpp for the ones that are known and intended).
#
# Usage: scripts/crosscheck-golden.sh [name ...]      (no names = every stream)
# Needs tmux. Uses a throwaway server (socket st-golden) that is killed at the end.
# Compared modulo trailing whitespace on each line and trailing blank lines; the
# cursor position is compared too. Exit status: 0 all equal, 1 some differ.
set -uo pipefail
cd "$(dirname "$0")/.."

command -v tmux >/dev/null || { echo "crosscheck-golden: tmux not found" >&2; exit 2; }
unset TMUX
SOCK=st-golden

work="$(mktemp -d "${TMPDIR:-/tmp}/st-cross.XXXXXX")"
cleanup() { tmux -L "$SOCK" kill-server 2>/dev/null; rm -rf "$work"; }
trap cleanup EXIT
printf 'set -g status off\nset -g history-limit 100\nset -g escape-time 0\n' > "$work/tmux.conf"
T=(tmux -L "$SOCK" -f "$work/tmux.conf")

# The manifest lines look like:  {.name = "name", .cols = 80, .rows = 24},
streams=$(sed -n 's/^[[:space:]]*{\.name = "\([a-z0-9_]*\)", \.cols = \([0-9]*\), \.rows = \([0-9]*\)}.*/\1 \2 \3/p' tests/golden_test.cpp)
status=0
while read -r name cols rows; do
  if [ "$#" -gt 0 ]; then
    case " $* " in *" $name "*) ;; *) continue ;; esac
  fi
  rec="$PWD/tests/golden/$name.rec"
  txt="tests/golden/$name.txt"
  done_file="$work/$name.done"
  # stty -opost: the recording is already what the program wrote; no LF -> CR LF.
  # -echo: tmux answers queries (DA, DSR) on the pane's tty, which would echo them as text.
  "${T[@]}" kill-server 2>/dev/null
  "${T[@]}" new-session -d -x "$cols" -y "$rows" -s g \
    "stty -opost -echo; cat '$rec'; : > '$done_file'; sleep 60"
  for _ in $(seq 100); do [ -e "$done_file" ] && break; sleep 0.1; done
  sleep 0.2
  "${T[@]}" capture-pane -p -t g > "$work/$name.tmux"
  cursor=$("${T[@]}" display -p -t g '#{cursor_y},#{cursor_x}')
  "${T[@]}" kill-server 2>/dev/null

  # Normalise: strip trailing blanks per line and trailing empty lines.
  norm() {
    sed -e 's/[[:space:]]*$//' |
      awk '{ a[NR] = $0 } END { n = NR; while (n > 0 && a[n] == "") n--; for (i = 1; i <= n; i++) print a[i] }'
  }
  head -n -1 "$txt" | norm > "$work/$name.ours"          # last line is the cursor line
  # capture-pane prints a tab where the program moved by tab; expand it (default stops).
  expand < "$work/$name.tmux" | norm > "$work/$name.theirs"
  ours_cursor=$(tail -n 1 "$txt" | sed 's/^cursor: //')
  if diff -u --label "ours:$name" --label "tmux:$name" "$work/$name.ours" "$work/$name.theirs" \
     && [ "$cursor" = "$ours_cursor" ]; then
    printf 'same     %s\n' "$name"
  else
    printf 'DIFFERS  %s (cursor ours %s, tmux %s)\n' "$name" "$ours_cursor" "$cursor"
    status=1
  fi
done <<< "$streams"
exit $status
