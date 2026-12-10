#!/usr/bin/env bash
# Copyright 2026 CloudPDF LTD
# SPDX-License-Identifier: Apache-2.0

# Checks target-args.sh against the golden args.gn files in target-args/, on a
# Linux and a Mac host. <target>.mac-host.gn replaces <target>.gn on a Mac. The
# goldens hold the floors of the app libraries too (iOS, Android, macOS): a
# floor decides which devices load the library, so changing one in
# target-args.sh fails here until its goldens are changed on purpose.
#
# Usage: scripts/embedpdf-runtime/tests/target-args.test.sh

set -euo pipefail

TESTS_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TARGET_ARGS="$TESTS_DIR/../target-args.sh"
GOLDEN_DIR="$TESTS_DIR/target-args"

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

failures=0
fail() {
  echo "FAIL: $*" >&2
  failures=$((failures + 1))
}

# A uname that answers for the host under test.
for host in Linux Darwin; do
  mkdir -p "$WORK/$host"
  printf '#!/bin/sh\necho %s\n' "$host" > "$WORK/$host/uname"
  chmod +x "$WORK/$host/uname"
done

# Every target of target-args.sh has a golden, and every golden a target.
targets="$(sed -n -E 's/^  ([a-z0-9-]+( \| [a-z0-9-]+)*)\)$/\1/p' "$TARGET_ARGS" |
  tr -d ' ' | tr '|' '\n' | sort)"
goldens="$(ls "$GOLDEN_DIR" | sed -n 's/^\([^.]*\)\.gn$/\1/p' | sort)"
if [[ "$targets" != "$goldens" ]]; then
  fail "the targets of target-args.sh and the goldens differ"
  diff <(echo "$targets") <(echo "$goldens") >&2 || true
fi

for target in $targets; do
  for host in Linux Darwin; do
    golden="$GOLDEN_DIR/$target.gn"
    if [[ "$host" == "Darwin" && -f "$GOLDEN_DIR/$target.mac-host.gn" ]]; then
      golden="$GOLDEN_DIR/$target.mac-host.gn"
    fi
    if ! PATH="$WORK/$host:$PATH" "$TARGET_ARGS" "$target" > "$WORK/actual" 2> "$WORK/err"; then
      fail "$target ($host host): $(cat "$WORK/err")"
      continue
    fi
    if ! cmp -s "$WORK/actual" "$golden"; then
      fail "$target ($host host) differs from $(basename "$golden")"
      diff "$golden" "$WORK/actual" >&2 || true
    fi
  done
done

if "$TARGET_ARGS" no-such-target > /dev/null 2>&1; then
  fail "an unknown target was accepted"
fi
if "$TARGET_ARGS" > /dev/null 2>&1; then
  fail "a missing target was accepted"
fi

if ((failures)); then
  echo "target-args: $failures failure(s)" >&2
  exit 1
fi
echo "target-args: $(echo "$targets" | wc -l | tr -d ' ') targets on a Linux and a Mac host: ok"
