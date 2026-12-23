#!/bin/bash
# Runs one installed input method over a frozen test set, and records its version and memory use.
#
#   mac/run-ime.sh NAME SOURCE_ID APP TESTSET [--app chat|formal] [CONDITION...]
#
#   NAME       what to call it in the results (any name: out/<condition>/NAME.tsv)
#   SOURCE_ID  its input source, as `mac/imedrive.app/Contents/MacOS/imedrive --list` prints it; it must be enabled
#   APP        its bundle, e.g. "$HOME/Library/Input Methods/McBopomofo.app" (version, fingerprint, and whose memory to sample)
#   TESTSET    ../../tests/fair/<set>.tsv; the typed condition uses <set>-typed.tsv beside it
#   --app      type every row from the chat app or from the formal app. Without it each row comes from the app its
#              `profile` column names. For an input method that picks its settings by app, run it once with each.
#   CONDITION  primary, context, typed; all three when none is given. A finished run is skipped, a stopped one resumes.
#              After primary, context and typed do not type a row again whose input is the same as in primary (the same
#              keys, no text before the caret): it takes primary's output. context types 300 of its other rows first and
#              the rest only if one of them comes out differently (PROTOCOL.md section 7.4).
#
# Results go to ./out (or $OUT): <condition>/NAME.tsv (the typed text), bundles/<condition>-NAME.json, the per-second
# memory log memory/<condition>-NAME.tsv, and each process's peak in memory.tsv.
# Build the driver first (mac/build.sh). This script does not touch the input method's settings or user data: turn its
# learning off and move its learned and custom phrases aside yourself, as PROTOCOL.md section 3a asks. Leave the keyboard,
# mouse and window focus alone while it types. The current input source is left on the one that was tested.
set -u
[ $# -ge 4 ] || { sed -n '2,21p' "$0" >&2; exit 2; }
OUT=${OUT:-$PWD/out}; mkdir -p "$OUT"
# One input method can be typed at a time: a second copy of this script stops here.
[ -n "${RUN_IME_LOCKED:-}" ] || RUN_IME_LOCKED=1 exec lockf -k -t 0 "$OUT/run.lock" "$0" "$@"
NAME=$1 SRC=$2 APP=$3 SET=$(cd "$(dirname "$4")" && pwd)/$(basename "$4"); shift 4
M=$(cd "$(dirname "$0")" && pwd); FE=$(dirname "$M")
BINS=(--bin "$M/imedrive.app" --chat-bin "$M/imedrive-chat.app"); WARM=$M/imedrive.app
if [ "${1:-}" = --app ]; then
  case $2 in chat) WARM=$M/imedrive-chat.app ;; formal) ;; *) echo "--app chat|formal" >&2; exit 2 ;; esac
  BINS=(--bin "$WARM"); shift 2
fi
[ $# -gt 0 ] || set -- primary context typed

[ -d "$APP/Contents" ] || { echo "$APP is not an app bundle" >&2; exit 2; }
"$M/imedrive.app/Contents/MacOS/imedrive" --list | cut -f1 | grep -qx "$SRC" || { echo "input source $SRC is not enabled (see imedrive --list)" >&2; exit 2; }
say() { echo "$(date '+%F %T') $*" | tee -a "$OUT/run.log"; }
idle() { ioreg -c IOHIDSystem | awk '/HIDIdleTime/ { print int($NF / 1e9); exit }'; }
sampler="" awake=""
trap 'kill $sampler $awake 2>/dev/null' EXIT  # caffeinate waits for this script, so it is killed, not waited for
trap 'exit 130' INT TERM HUP
caffeinate -dimsu -w $$ & awake=$!

for cond in "$@"; do
  set_=$SET; ctx=()
  case $cond in primary) ;; context) ctx=(--context --probe 300) ;; typed) set_=${SET%.tsv}-typed.tsv ;; *) echo "unknown condition $cond" >&2; exit 2 ;; esac
  [ "$cond" != primary ] && [ -f "$OUT/primary/$NAME.tsv" ] && ctx+=(--primary "$OUT/primary/$NAME.tsv")
  out=$OUT/$cond/$NAME.tsv
  [ -f "$out" ] && { say "SKIP $cond $NAME: $out exists"; continue; }
  mkdir -p "$OUT/$cond" "$OUT/memory" "$OUT/bundles"
  # a key or a click during a run lands in the driver's window
  while [ "$(idle)" -lt 120 ]; do say "WAIT $cond $NAME: key or mouse input $(idle) s ago"; sleep 30; done
  python3 -I "$M/record.py" sample "$APP" "$OUT/memory/$cond-$NAME.tsv" "$OUT/memory.tsv" "$cond" "$NAME" & sampler=$!
  # Two rows that are in no test set, so the input method has started and loaded its models before the first test row,
  # and so one that does not compose here (no licence, a missing permission) is caught before the test set is typed.
  w=$OUT/warmup-$NAME.tsv; rm -f "$w"
  (cd "$FE" && python3 -I -c 'import sys; sys.path.insert(0, "../corpus-evaluator"); from evaluate import to_keys
for i, z in enumerate(["ㄐㄧㄣ ㄊㄧㄢ ㄊㄧㄢ ㄑㄧˋ ㄏㄣˇ ㄏㄠˇ", "ㄊㄨˊ ㄕㄨ ㄍㄨㄢˇ ㄌㄧˇ ㄈㄟ ㄔㄤˊ ㄢ ㄐㄧㄥˋ"]): print(f"warm{i}\t\t{to_keys(z)}")') > "$w.keys"
  open -W -n "$WARM" --args --source "$SRC" --rows "$w.keys" --out "$w"
  if ! python3 -I -c 'import re, sys; sys.exit(not re.search("[一-鿿]", open(sys.argv[1], encoding="utf-8").read()))' "$w" 2>/dev/null; then
    say "NOT COMPOSING $cond $NAME: the warm-up rows came out without Chinese; the test set was not typed"; cat "$w" 2>/dev/null
    kill -KILL "$sampler"; sampler=""  # no peak row in memory.tsv for a run that typed nothing
    rm -f "$w" "$w.keys"; exit 20
  fi
  rm -f "$w" "$w.keys"
  python3 -I "$M/record.py" bundle "$APP" > "$OUT/bundles/$cond-$NAME.json" || exit 1
  say "START $cond $NAME"
  (cd "$FE" && python3 -I run.py mac "$set_" "$out" --source "$SRC" "${BINS[@]}" ${ctx[@]+"${ctx[@]}"}) || { say "FAIL $cond $NAME; run the same command again to resume"; exit 1; }
  kill "$sampler"; wait "$sampler" 2>/dev/null; sampler=""
  say "END $cond $NAME"
done
