#!/usr/bin/env bash
# Copyright 2026 CloudPDF LTD
# SPDX-License-Identifier: Apache-2.0

# Checks emsdk-version.sh: each wasm target of target-args.sh has an emsdk, no
# other target has one, and --check takes only the target's own.
#
# Usage: scripts/embedpdf-runtime/tests/emsdk-version.test.sh

set -euo pipefail

TESTS_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
EMSDK_VERSION="$TESTS_DIR/../emsdk-version.sh"
TARGET_ARGS="$TESTS_DIR/../target-args.sh"

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

failures=0
fail() {
  echo "FAIL: $*" >&2
  failures=$((failures + 1))
}

# A checkout whose third_party/emsdk has emsdk $1 active, as emscripten writes
# the file: quoted.
activate() {
  mkdir -p "$WORK/third_party/emsdk/upstream/emscripten"
  printf '"%s"\n' "$1" > "$WORK/third_party/emsdk/upstream/emscripten/emscripten-version.txt"
}
check() {
  PDF_RUNTIME_SOURCE_DIR="$WORK" "$EMSDK_VERSION" --check "$1" > /dev/null 2>&1
}

targets="$(sed -n -E 's/^  ([a-z0-9-]+( \| [a-z0-9-]+)*)\)$/\1/p' "$TARGET_ARGS" |
  tr -d ' ' | tr '|' '\n' | sort)"
for target in $targets; do
  version="$("$EMSDK_VERSION" "$target")"
  case "$target" in
    wasm32) want=3.1.72 ;;
    wasm32-eh) want=4.0.0 ;;
    *) want="" ;;
  esac
  if [[ "$version" != "$want" ]]; then
    fail "$target: emsdk '${version}', want '${want}'"
  fi
done

if "$EMSDK_VERSION" wasm32-new > /dev/null 2>&1; then
  fail "a wasm target without an emsdk was accepted"
fi

# No emsdk: a wasm target fails, any other target passes.
if check wasm32; then
  fail "wasm32 passed without an emsdk"
fi
if ! check linux-x64; then
  fail "linux-x64 failed without an emsdk"
fi
activate 3.1.72
if ! check wasm32; then
  fail "wasm32 failed on 3.1.72"
fi
if check wasm32-eh; then
  fail "wasm32-eh passed on 3.1.72"
fi
activate 4.0.0
if ! check wasm32-eh; then
  fail "wasm32-eh failed on 4.0.0"
fi
if check wasm32; then
  fail "wasm32 passed on 4.0.0"
fi

if ((failures)); then
  echo "emsdk-version: $failures failure(s)" >&2
  exit 1
fi
echo "emsdk-version: $(echo "$targets" | wc -l | tr -d ' ') targets: ok"
