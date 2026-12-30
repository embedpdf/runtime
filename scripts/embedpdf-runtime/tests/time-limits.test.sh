#!/usr/bin/env bash
# Copyright 2026 CloudPDF LTD
# SPDX-License-Identifier: Apache-2.0

# Checks time-limits.sh, which run-target.sh sources, with fake processes and
# no simulator or emulator: one that ends on TERM, one that ignores it, one
# that ignores it and has a child, one that prints and ignores it.
# - with_timeout returns the command's own status when it ends in time, and a
#   $( ... ) capture around it ends with the command;
# - a command out of time gets TERM, and KILL only when TERM was not enough,
#   within the bounds the limits give; the command is gone when it returns;
# - with --quiet the command's output is gone, with_timeout's own lines are
#   not, and the command is still its own child, which a stop reaches;
# - stop_process does the same to a process this shell started, as
#   run-target.sh stops its emulator, and reaps it.
# It also checks run-target.sh: it waits for nothing itself, runs every
# cleanup command under with_timeout, and hands with_timeout programs, not
# functions of its own.
#
# Each case runs under a limit of the test's own, so a helper that waits
# without one fails the case instead of hanging the test. The test runs no
# ps, which can stall on a busy machine: each fake records its pid, and what a
# case started is ended with KILL right after it, by those pids. Nothing the
# test started is running at the end. Runs under bash 3.2 (macOS) and bash 5
# (the release gate, on Ubuntu); needs python3 for the time.
#
# Usage: scripts/embedpdf-runtime/tests/time-limits.test.sh

set -uo pipefail

TESTS_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
SCRIPTS_DIR="$(dirname "$TESTS_DIR")"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT
FAILURES="$WORK/failures"
: >"$FAILURES"
# The fakes of the case that runs, and of the cases before it.
: >"$WORK/pids"
: >"$WORK/pids.ended"

# A case runs in a subshell: it records its failures in a file.
fail() {
  echo "FAIL: $*" | tee -a "$FAILURES" >&2
}

# Seconds since the epoch, to the millisecond, and arithmetic on them.
now() {
  python3 -c 'import time; print("%.3f" % time.time())'
}
elapsed() {
  awk -v a="$1" -v b="$2" 'BEGIN { printf "%.2f", b - a }'
}
plus() {
  awk 'BEGIN { s = 0; for (i = 1; i < ARGC; i++) s += ARGV[i]; print s }' "$@"
}
# Whether $1 <= $2 <= $3.
between() {
  awk -v a="$1" -v b="$2" -v c="$3" 'BEGIN { exit !(a <= b && b <= c) }'
}

# The fakes, each a script in $WORK that records its name and pid.
fake() {
  printf '#!/bin/bash\necho "%s $$" >>"%s/pids"\n%s\n' "$1" "$WORK" "$2" >"$WORK/$1"
  chmod +x "$WORK/$1"
}
fake ends-on-term "trap 'exit 0' TERM
while :; do sleep 0.1; done"
fake ignores-term "trap '' TERM
while :; do sleep 0.1; done"
fake ignores-term-with-child "trap '' TERM
\"$WORK/ignores-term\" &
while :; do sleep 0.1; done"
fake prints-and-ignores-term "trap '' TERM
echo printed
echo printed-error >&2
while :; do sleep 0.1; done"

# The pid the fake $1 recorded last.
pid_of() {
  awk -v name="$1" '$1 == name { pid = $2 } END { print pid }' "$WORK/pids"
}

# The fakes in the file $1 still there, "<name> <pid>" per line. kill -0 sees
# a process that has ended but was not reaped too.
running_fakes() {
  local name pid
  while read -r name pid; do
    if kill -0 "$pid" 2>/dev/null; then
      echo "$name $pid"
    fi
  done <"$1"
}

# Ends the fakes of the case that ran, a second after KILL at the most, and
# moves their pids to pids.ended. Only pids seconds old get KILL.
kill_fakes() {
  local name pid deadline=$((SECONDS + 2))
  while read -r name pid; do
    kill -KILL "$pid" 2>/dev/null
  done < <(running_fakes "$WORK/pids")
  while [[ -n "$(running_fakes "$WORK/pids")" ]] && ((SECONDS < deadline)); do
    sleep 0.1
  done
  cat "$WORK/pids" >>"$WORK/pids.ended"
  : >"$WORK/pids"
}

CASE_LIMIT=20
# Runs the case $1 (a function) in a subshell, and fails it if it is still
# running after CASE_LIMIT seconds; it is then ended with KILL, with every
# fake. The test's own timing, not time-limits.sh's.
run_case() {
  local name="$1" before
  before="$(wc -l <"$FAILURES")"
  "$name" &
  local pid=$! deadline=$((SECONDS + CASE_LIMIT + 1))
  while kill -0 "$pid" 2>/dev/null; do
    if ((SECONDS >= deadline)); then
      fail "$name: not ended in ${CASE_LIMIT}s: a wait without a limit"
      kill -KILL "$pid" 2>/dev/null
      break
    fi
    sleep 0.1
  done
  kill_fakes
  wait "$pid" 2>/dev/null
  if (("$(wc -l <"$FAILURES")" == before)); then
    echo "ok: $name"
  else
    echo "FAILED: $name"
  fi
}

# The functions under test, with short limits. Sourced in the test's shell, as
# in run-target.sh's, so that the fakes are its children.
if ! source "$SCRIPTS_DIR/time-limits.sh"; then
  fail "no $SCRIPTS_DIR/time-limits.sh"
fi
TERM_LIMIT=1
KILL_LIMIT=1
LIMIT=1
# A bound's slack: polls and process starts, on a busy runner too. A wait
# without a limit takes CASE_LIMIT.
SLACK=2.5

# Runs with_timeout $LIMIT on the fake $2 ($1: "" or --quiet) and checks its
# status, its time, its lines, whether it used KILL ($3: "kill" or "no kill"),
# and that the fake is gone when it returns.
timed_out() {
  local quiet="$1" fake="$2" want_kill="$3" start end status=0
  start="$(now)"
  with_timeout $quiet "$LIMIT" "$WORK/$fake" >"$WORK/$fake.out" 2>"$WORK/$fake.err" ||
    status=$?
  end="$(now)"
  local took low high called="with_timeout${quiet:+ $quiet} $LIMIT $fake"
  took="$(elapsed "$start" "$end")"
  if [[ "$want_kill" == kill ]]; then
    low="$(plus "$LIMIT" "$TERM_LIMIT")"
    high="$(plus "$LIMIT" 1 "$TERM_LIMIT" 1 "$SLACK")"
  else
    low="$LIMIT"
    high="$(plus "$LIMIT" 1 "$SLACK")"
  fi
  if ((status != 124)); then
    fail "$called: status $status, want 124"
  fi
  if ! between "$low" "$took" "$high"; then
    fail "$called: took ${took}s, want ${low}s to ${high}s"
  fi
  if ! grep -q "^timed out after ${LIMIT}s: $WORK/$fake\$" "$WORK/$fake.err"; then
    fail "$called: no 'timed out' line in: $(cat "$WORK/$fake.err")"
  fi
  if [[ "$want_kill" == kill ]] && ! grep -q 'after TERM: KILL$' "$WORK/$fake.err"; then
    fail "$called: KILL needed but not said: $(cat "$WORK/$fake.err")"
  fi
  if [[ "$want_kill" != kill ]] && grep -q KILL "$WORK/$fake.err"; then
    fail "$called: KILL not needed but used: $(cat "$WORK/$fake.err")"
  fi
  local pid
  pid="$(pid_of "$fake")"
  if [[ -z "$pid" ]]; then
    fail "$called: the fake never started"
  elif kill -0 "$pid" 2>/dev/null; then
    fail "$called: the command ($pid) still there (running or not reaped) after it returned"
  fi
  echo "$called: $status in ${took}s"
}

in_time() {
  local status=0 start end out
  start="$(now)"
  with_timeout 5 sh -c 'echo out; echo err >&2; exit 3' >"$WORK/out" 2>"$WORK/err" ||
    status=$?
  end="$(now)"
  if ((status != 3)); then
    fail "with_timeout on a command that exits 3: status $status"
  fi
  if [[ "$(cat "$WORK/out")" != out || "$(cat "$WORK/err")" != err ]]; then
    fail "with_timeout: output '$(cat "$WORK/out")', errors '$(cat "$WORK/err")'"
  fi
  if ! between 0 "$(elapsed "$start" "$end")" 1; then
    fail "with_timeout on a command that ends at once: took $(elapsed "$start" "$end")s"
  fi
  status=0
  with_timeout --quiet 5 sh -c 'echo out; echo err >&2; exit 3' >"$WORK/out" 2>"$WORK/err" ||
    status=$?
  if ((status != 3)) || [[ -s "$WORK/out" || -s "$WORK/err" ]]; then
    fail "with_timeout --quiet: status $status, output '$(cat "$WORK/out")'," \
      "errors '$(cat "$WORK/err")'"
  fi
  if ! with_timeout 5 true; then
    fail "with_timeout 5 true: failed"
  fi
  start="$(now)"
  out="$(with_timeout 5 echo captured)"
  end="$(now)"
  if [[ "$out" != captured ]] || ! between 0 "$(elapsed "$start" "$end")" 1; then
    fail "\$(with_timeout 5 echo captured): '$out' in $(elapsed "$start" "$end")s"
  fi
}

term_is_enough() { timed_out "" ends-on-term "no kill"; }
term_is_ignored() { timed_out "" ignores-term kill; }

# Its child keeps running: time-limits.sh stops the process alone.
with_a_child() {
  timed_out "" ignores-term-with-child kill
  if kill -0 "$(pid_of ignores-term)" 2>/dev/null; then
    echo "  its child: still running, as time-limits.sh says"
  fi
}

# --quiet: no output of the command, with_timeout's lines, and the command is
# with_timeout's own child: a stop ends it.
quiet() {
  timed_out --quiet prints-and-ignores-term kill
  if [[ -s "$WORK/prints-and-ignores-term.out" ]] ||
    grep -q printed "$WORK/prints-and-ignores-term.err"; then
    fail "with_timeout --quiet: the command's output shows:" \
      "$(cat "$WORK/prints-and-ignores-term.out" "$WORK/prints-and-ignores-term.err")"
  fi
}

# A capture ends with the command.
capture_ends() {
  local start end out status=0
  start="$(now)"
  out="$(with_timeout "$LIMIT" "$WORK/prints-and-ignores-term" 2>/dev/null)" || status=$?
  end="$(now)"
  local took high
  took="$(elapsed "$start" "$end")"
  high="$(plus "$LIMIT" 1 "$TERM_LIMIT" 1 "$SLACK")"
  if [[ "$out" != printed || "$status" != 124 ]] || ! between 0 "$took" "$high"; then
    fail "\$(with_timeout $LIMIT a printing fake): '$out', $status, ${took}s (bound ${high}s)"
  fi
  echo "\$(with_timeout $LIMIT a printing fake): '$out', $status in ${took}s"
}

# stop_process on a fake this shell started ($1), as run-target.sh stops its
# emulator; $2: "kill" or "no kill".
stopped() {
  local fake="$1" want_kill="$2" status=0 start end
  "$WORK/$fake" &
  local pid=$!
  sleep 0.5
  start="$(now)"
  stop_process "$pid" "$fake" 2>"$WORK/$fake.stop.err" || status=$?
  end="$(now)"
  local took high
  took="$(elapsed "$start" "$end")"
  if [[ "$want_kill" == kill ]]; then
    high="$(plus "$TERM_LIMIT" 1 "$SLACK")"
    # Its line, once and first; bash's own notice of a child that a signal
    # ended ("... Killed: 9 ...") may follow it.
    if ((status != 1)) || [[ "$(head -n 1 "$WORK/$fake.stop.err")" != \
      "$fake did not end in ${TERM_LIMIT}s after TERM: KILL" ]] ||
      (("$(grep -c KILL "$WORK/$fake.stop.err")" != 1)); then
      fail "stop_process $fake: status $status, said: $(cat "$WORK/$fake.stop.err")"
    fi
    if ! between "$TERM_LIMIT" "$took" "$high"; then
      fail "stop_process $fake: took ${took}s, want ${TERM_LIMIT}s to ${high}s"
    fi
  else
    if ((status != 0)) || [[ -s "$WORK/$fake.stop.err" ]]; then
      fail "stop_process $fake: status $status, said: $(cat "$WORK/$fake.stop.err")"
    fi
    if ! between 0 "$took" 1; then
      fail "stop_process $fake: took ${took}s, want under 1s"
    fi
  fi
  # kill -0 sees a process that has ended but was not reaped too.
  if kill -0 "$pid" 2>/dev/null; then
    fail "stop_process $fake: $pid still there (running or not reaped) after it returned"
  fi
  echo "stop_process $fake: $status in ${took}s"
}

stop_ends_on_term() { stopped ends-on-term "no kill"; }
stop_ignores_term() { stopped ignores-term kill; }
stop_with_child() { stopped ignores-term-with-child kill; }

# run-target.sh waits for nothing itself (a wait there has no limit), runs
# every simctl, adb and avdmanager command of its cleanup under with_timeout,
# and hands with_timeout no function of its own: the command must be
# with_timeout's own child for a stop to reach it.
run_target_uses_limits() {
  local script="$SCRIPTS_DIR/run-target.sh"
  if ! grep -q '^source "$SOURCE_DIR/scripts/embedpdf-runtime/time-limits.sh"$' "$script"; then
    fail "run-target.sh does not source time-limits.sh"
  fi
  local waits
  waits="$(grep -n -E '(^|[;&|(]|[[:space:]])wait([[:space:]]|$)' "$script" |
    grep -v -E '^[0-9]+:[[:space:]]*#')"
  if [[ -n "$waits" ]]; then
    fail "run-target.sh waits itself: $waits"
  fi
  local name bare
  for name in remove_simulators stop_emulator; do
    bare="$(awk -v f="$name() {" '$0 == f { on = 1; next } on && /^}/ { on = 0 } on' "$script" |
      grep -E 'simctl|adb |AVDMANAGER"' | grep -v -E '^[[:space:]]*(#|echo |with_timeout )')"
    if [[ -n "$bare" ]]; then
      fail "run-target.sh $name runs without a limit: $bare"
    fi
  done
  local functions command
  functions="$(sed -n -E 's/^([A-Za-z_][A-Za-z0-9_]*)\(\) \{$/\1/p' "$script")"
  while read -r command; do
    if grep -q -x -- "$command" <<<"$functions"; then
      fail "run-target.sh hands with_timeout its function $command"
    fi
  done < <(sed -n -E 's/.*with_timeout (--quiet )?"\$[A-Z_]+" ([^ ]+).*/\2/p' "$script")
}

for name in in_time term_is_enough term_is_ignored with_a_child quiet capture_ends \
  stop_ends_on_term stop_ignores_term stop_with_child run_target_uses_limits; do
  run_case "$name"
done

left="$(running_fakes "$WORK/pids.ended" | paste -sd' ' -)"
if [[ -n "$left" ]]; then
  fail "still running at the end: $left"
fi

failures="$(wc -l <"$FAILURES" | tr -d ' ')"
if [[ "$failures" != 0 ]]; then
  echo "$failures failure(s)" >&2
  exit 1
fi
echo "time-limits.sh: every stop within its limit, KILL only when needed, nothing left"
