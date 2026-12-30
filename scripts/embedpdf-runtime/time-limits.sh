# Copyright 2026 CloudPDF LTD
# SPDX-License-Identifier: Apache-2.0

# Time limits for the commands a script runs and the processes it stops, in
# bash 3.2 (macOS), Git Bash (Windows) and bash 5 (Linux), which share no
# wait -n, wait -t or timeout(1). Nothing here waits without a limit: it runs
# no command but the short sleep between two polls of a process (kill -0), and
# `wait` only reaps a process that has ended.
#
# A process is stopped by its pid alone, not with the processes it started:
# reading those takes ps, which has no limit of its own (it stalled for tens
# of seconds on a busy Mac). So with_timeout runs its command as this shell's
# own child, and a process the stopped one started keeps running (the
# emulator's crashpad_handler ends once the emulator has; on GitHub the runner
# ends what is left after the job). A $( ... ) capture around with_timeout
# ends with the command only if the command leaves nothing behind that holds
# its output: true of adb shell, the one capture in run-target.sh.
#
# A file to source, not a command: only the shell that started a process can
# reap it, and stop_process reaps the processes of the shell that calls it
# (run-target.sh's emulator). Tested by tests/time-limits.test.sh.

# Seconds a process stop_process stops gets to end after TERM, and then after
# KILL.
TERM_LIMIT=10
KILL_LIMIT=5

# Waits until the process $2 has ended, for at least $1 seconds and at most
# one more. Fails if it is still running then.
wait_for_exit() {
  local deadline=$((SECONDS + $1 + 1))
  while kill -0 "$2" 2>/dev/null; do
    if ((SECONDS >= deadline)); then
      return 1
    fi
    sleep 0.1
  done
  return 0
}

# Reaps the process $1 if it is this shell's and has ended; leaves it if not.
reap_if_ended() {
  if ! kill -0 "$1" 2>/dev/null; then
    wait "$1" 2>/dev/null || true
  fi
}

# Stops the process $1 ($2 names it in messages): TERM, TERM_LIMIT seconds for
# it to end, then KILL, KILL_LIMIT seconds more; then reaps it if it is this
# shell's. Returns 0 when TERM was enough. When KILL was needed it says so in
# one line and returns 1; a process even KILL left running (stuck in the
# kernel) is named in a second line.
stop_process() {
  local pid="$1" name="${2:-process $1}"
  kill -TERM "$pid" 2>/dev/null || true
  if wait_for_exit "$TERM_LIMIT" "$pid"; then
    reap_if_ended "$pid"
    return 0
  fi
  echo "$name did not end in ${TERM_LIMIT}s after TERM: KILL" >&2
  kill -KILL "$pid" 2>/dev/null || true
  if ! wait_for_exit "$KILL_LIMIT" "$pid"; then
    echo "$name: still running ${KILL_LIMIT}s after KILL" >&2
  fi
  reap_if_ended "$pid"
  return 1
}

# Runs a command ($2...) for up to $1 seconds, as this shell's own child, so
# that a stop reaches the command itself: it must be a program, not a shell
# function (which would run in a subshell, with the program under it). With
# --quiet first, the command's output is discarded; with_timeout's own lines
# still show. Returns the command's status when it ends in time. Otherwise it
# says so, stops it (stop_process) and returns 124, as timeout(1) does. The
# command runs in the background, so its input is empty (/dev/null).
with_timeout() {
  local quiet=""
  if [[ "$1" == --quiet ]]; then
    quiet=1
    shift
  fi
  local seconds="$1"
  shift
  if [[ -n "$quiet" ]]; then
    "$@" >/dev/null 2>&1 &
  else
    "$@" &
  fi
  local pid=$!
  if wait_for_exit "$seconds" "$pid"; then
    local status=0
    wait "$pid" || status=$?
    return "$status"
  fi
  echo "timed out after ${seconds}s: $*" >&2
  stop_process "$pid" "$*" || true
  return 124
}
