#!/usr/bin/env bash
# Copyright 2026 CloudPDF LTD
# SPDX-License-Identifier: Apache-2.0

set -euo pipefail

SOURCE_DIR="${PDF_RUNTIME_SOURCE_DIR:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
TARGET="${1:-}"
if [[ -z "$TARGET" ]]; then
  echo "usage: $0 <target>" >&2
  exit 1
fi

# The target's gn arguments (target-args.sh); its operating system and CPU
# choose the dependencies and the Linux sysroot.
GN_ARGS="$("$SOURCE_DIR/scripts/embedpdf-runtime/target-args.sh" "$TARGET")"
GN_TARGET_OS="$(sed -n 's/^target_os="\(.*\)"$/\1/p' <<<"$GN_ARGS")"
GN_TARGET_CPU="$(sed -n 's/^target_cpu="\(.*\)"$/\1/p' <<<"$GN_ARGS")"

# A wasm target builds with its own emsdk (emsdk-version.sh): stop before the
# sync if another one is active.
"$SOURCE_DIR/scripts/embedpdf-runtime/emsdk-version.sh" --check "$TARGET"

PDF_RUNTIME_TARGET_OS_LIST="${PDF_RUNTIME_TARGET_OS_LIST:-$GN_TARGET_OS}" \
  "$SOURCE_DIR/scripts/embedpdf-runtime/ensure-deps.sh"

"$SOURCE_DIR/scripts/embedpdf-runtime/apply-patches.sh" "$TARGET"

if [[ "$TARGET" == linux-* ]]; then
  (
    cd "$SOURCE_DIR"
    build/install-build-deps.sh --no-prompt
    build/linux/sysroot_scripts/install-sysroot.py "--arch=$GN_TARGET_CPU"
  )
fi

# Android builds host tools too (nasm, for android-x64). On a Linux host they
# build with //build's Linux sysroot for the host's CPU, which gn requires.
if [[ "$TARGET" == android-* && "$(uname -s)" == Linux ]]; then
  case "$(uname -m)" in
    x86_64) HOST_CPU=x64 ;;
    aarch64) HOST_CPU=arm64 ;;
    *) HOST_CPU="$(uname -m)" ;;
  esac
  (
    cd "$SOURCE_DIR"
    build/linux/sysroot_scripts/install-sysroot.py "--arch=$HOST_CPU"
  )
fi

OUT="$SOURCE_DIR/out/embedpdf-runtime/$TARGET"
mkdir -p "$OUT"

printf '%s\n' "$GN_ARGS" > "$OUT/args.gn"

(
  cd "$SOURCE_DIR"
  gn gen "$OUT"
  ninja -C "$OUT" pdfium
)

echo "$OUT"
