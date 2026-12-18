#!/usr/bin/env bash
# Copyright 2026 CloudPDF LTD
# SPDX-License-Identifier: Apache-2.0

set -euo pipefail

SOURCE_DIR="${PDF_RUNTIME_SOURCE_DIR:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
PATCH_DIR="$SOURCE_DIR/patches/embedpdf-runtime"
TARGET="${1:-}"

if [[ -z "$TARGET" ]]; then
  echo "usage: $0 <target>" >&2
  exit 1
fi

apply_patch_file() {
  local workdir="$1"
  local patch_file="$2"

  if [[ ! -d "$workdir" ]]; then
    echo "patch workdir does not exist: $workdir" >&2
    exit 1
  fi

  if [[ ! -f "$patch_file" ]]; then
    echo "patch file does not exist: $patch_file" >&2
    exit 1
  fi

  (
    cd "$workdir"

    if patch --dry-run --forward --batch -p1 < "$patch_file" >/dev/null; then
      echo "Applying $patch_file"
      patch --forward --batch -p1 < "$patch_file"
      return
    fi

    if patch --dry-run --reverse --batch -p1 < "$patch_file" >/dev/null; then
      echo "Already applied $patch_file"
      return
    fi

    echo "Could not apply $patch_file" >&2
    patch --dry-run --forward --batch -p1 < "$patch_file" >&2 || true
    exit 1
  )
}

copy_patch_file() {
  local src="$1"
  local dst="$2"

  if [[ ! -f "$src" ]]; then
    echo "patch file does not exist: $src" >&2
    exit 1
  fi

  mkdir -p "$(dirname "$dst")"

  if [[ -f "$dst" ]] && cmp -s "$src" "$dst"; then
    echo "Already copied $dst"
    return
  fi

  echo "Copying $src to $dst"
  cp "$src" "$dst"
}

"$SOURCE_DIR/scripts/embedpdf-runtime/unapply-patches.sh"

# The redaction-only Skia target uses stroking without SkPaint. Keep the
# paint-dependent SkStrokeRec methods in a separate compilation unit so the
# geometry archive does not inherit Skia's renderer/font dependency graph.
apply_patch_file "$SOURCE_DIR/third_party/skia" \
  "$PATCH_DIR/skia/geometry-only-stroke.patch"

case "$TARGET" in
  wasm32)
    apply_patch_file "$SOURCE_DIR/build" "$PATCH_DIR/wasm/build.patch"
    copy_patch_file "$PATCH_DIR/wasm/config.gn" "$SOURCE_DIR/build/config/wasm/BUILD.gn"
    ;;
  wasm32-eh)
    # wasm32's, with the emscripten config of rule wasm-exceptions.
    apply_patch_file "$SOURCE_DIR/build" "$PATCH_DIR/wasm/build.patch"
    copy_patch_file "$PATCH_DIR/wasm/config-eh.gn" "$SOURCE_DIR/build/config/wasm/BUILD.gn"
    ;;
  linuxmusl-*)
    apply_patch_file "$SOURCE_DIR" "$PATCH_DIR/musl/pdfium.patch"
    apply_patch_file "$SOURCE_DIR/build" "$PATCH_DIR/musl/build.patch"
    copy_patch_file "$PATCH_DIR/musl/toolchain.gn" "$SOURCE_DIR/build/toolchain/linux/musl/BUILD.gn"
    ;;
  darwin-*)
    # A static target takes its shared target's patches, except
    # shared-library.patch (rule static-apple-targets).
    if [[ "$TARGET" != *-static-* ]]; then
      apply_patch_file "$SOURCE_DIR" "$PATCH_DIR/shared-library.patch"
    fi
    apply_patch_file "$SOURCE_DIR/build" "$PATCH_DIR/mac/build.patch"
    ;;
  ios-*)
    if [[ "$TARGET" != *-static-* ]]; then
      apply_patch_file "$SOURCE_DIR" "$PATCH_DIR/shared-library.patch"
    fi
    apply_patch_file "$SOURCE_DIR/build" "$PATCH_DIR/mac/build.patch"
    # After mac/build.patch, which it is made against (rule mobile-targets).
    apply_patch_file "$SOURCE_DIR/build" "$PATCH_DIR/ios/build.patch"
    ;;
  android-*)
    apply_patch_file "$SOURCE_DIR" "$PATCH_DIR/shared-library.patch"
    ;;
  win32-*)
    apply_patch_file "$SOURCE_DIR" "$PATCH_DIR/shared-library.patch"
    apply_patch_file "$SOURCE_DIR/build" "$PATCH_DIR/win/build.patch"
    copy_patch_file "$PATCH_DIR/win/resources.rc" "$SOURCE_DIR/resources.rc"
    ;;
  linux-*)
    apply_patch_file "$SOURCE_DIR" "$PATCH_DIR/shared-library.patch"
    ;;
  *)
    echo "unknown target: $TARGET" >&2
    exit 1
    ;;
esac
