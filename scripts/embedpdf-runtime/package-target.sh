#!/usr/bin/env bash
# Copyright 2026 CloudPDF LTD
# SPDX-License-Identifier: Apache-2.0

set -euo pipefail

SOURCE_DIR="${PDF_RUNTIME_SOURCE_DIR:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
TARGET="${1:-}"
OUTPUT_DIR="${PDF_RUNTIME_ARTIFACT_DIR:-$SOURCE_DIR/out/embedpdf-runtime-artifacts}"

if [[ -z "$TARGET" ]]; then
  echo "usage: $0 <target>" >&2
  exit 1
fi

OUT="$SOURCE_DIR/out/embedpdf-runtime/$TARGET"
STAGING="$SOURCE_DIR/out/embedpdf-runtime-staging/$TARGET"
SHA="$(git -C "$SOURCE_DIR" rev-parse HEAD)"
SHORT_SHA="$(git -C "$SOURCE_DIR" rev-parse --short HEAD)"
ARCHIVE="$OUTPUT_DIR/libembedpdf-runtime-$TARGET-$SHORT_SHA.tar.gz"

case "$TARGET" in
  win32-*)
    LIB_SOURCE="$OUT/embedpdf.dll.lib"
    LIB_DEST="$STAGING/lib/embedpdf.dll.lib"
    DLL_SOURCE="$OUT/embedpdf.dll"
    DLL_DEST="$STAGING/bin/embedpdf.dll"
    ;;
  # The complete static library (rule static-apple-targets).
  darwin-static-* | ios-static-* | ios-sim-static-*)
    LIB_SOURCE="$OUT/obj/libembedpdf.a"
    LIB_DEST="$STAGING/lib/libembedpdf.a"
    ;;
  darwin-* | ios-*)
    LIB_SOURCE="$OUT/libembedpdf.dylib"
    LIB_DEST="$STAGING/lib/libembedpdf.dylib"
    ;;
  linux-*)
    LIB_SOURCE="$OUT/libembedpdf.so"
    LIB_DEST="$STAGING/lib/libembedpdf.so"
    ;;
  android-*)
    # The stripped library; lib.unstripped/ keeps the symbols.
    LIB_SOURCE="$OUT/libembedpdf.so"
    LIB_DEST="$STAGING/lib/libembedpdf.so"
    ;;
  linuxmusl-*|wasm32*)
    LIB_SOURCE="$OUT/obj/libembedpdf.a"
    LIB_DEST="$STAGING/lib/libembedpdf.a"
    ;;
  *)
    LIB_SOURCE="$OUT/obj/libembedpdf.a"
    LIB_DEST="$STAGING/lib/libembedpdf.a"
    ;;
esac

if [[ ! -f "$LIB_SOURCE" ]]; then
  echo "missing $LIB_SOURCE; run build-target.sh $TARGET first" >&2
  exit 1
fi
if [[ -n "${DLL_SOURCE:-}" && ! -f "$DLL_SOURCE" ]]; then
  echo "missing $DLL_SOURCE; run build-target.sh $TARGET first" >&2
  exit 1
fi

# The phone libraries export the C API and nothing else
# (docs/embedpdf/fork-ledger.md, rule runtime-exports). A static archive
# exports nothing itself: the app's link decides.
case "$TARGET" in
  darwin-static-* | ios-static-* | ios-sim-static-*) ;;
  ios-* | android-*)
    python3 "$SOURCE_DIR/scripts/embedpdf-runtime/check-exports.py" "$LIB_SOURCE"
    ;;
esac
# An Android library ships in every Android package as it is: of its ABI, 16 KB
# aligned, without JNI, needing only the system's C libraries
# (docs/embedpdf/fork-ledger.md, rule mobile-targets).
case "$TARGET" in
  android-*)
    python3 "$SOURCE_DIR/scripts/embedpdf-runtime/check-android-library.py" "$TARGET" "$LIB_SOURCE"
    ;;
esac

rm -rf "$STAGING"
mkdir -p "$STAGING/include" "$STAGING/lib" "$STAGING/LICENSES" "$OUTPUT_DIR"

cp -R "$SOURCE_DIR/public/." "$STAGING/include/"
cp "$LIB_SOURCE" "$LIB_DEST"
case "$TARGET" in
  darwin-static-* | ios-static-* | ios-sim-static-*) ;;
  darwin-* | ios-*)
    install_name_tool -id "@rpath/libembedpdf.dylib" "$LIB_DEST"
    ;;
esac
if [[ -n "${DLL_SOURCE:-}" ]]; then
  mkdir -p "$(dirname "$DLL_DEST")"
  cp "$DLL_SOURCE" "$DLL_DEST"
fi
cp "$OUT/args.gn" "$STAGING/args.gn"
# A wasm archive names its emsdk (rule wasm-exceptions): a program links it
# with the same one.
EMSDK_METADATA=""
if [[ "$TARGET" == wasm32* ]]; then
  EMSDK_METADATA=$',\n  "emsdkVersion": "'"$("$SOURCE_DIR/scripts/embedpdf-runtime/emsdk-version.sh" "$TARGET")"'"'
fi
cp "$SOURCE_DIR/LICENSE" "$STAGING/LICENSES/PDFIUM_LICENSE"

cat > "$STAGING/BUILD-METADATA.json" <<EOF
{
  "name": "embedpdf-runtime",
  "target": "$TARGET",
  "sha": "$SHA",
  "createdAt": "$(date -u +"%Y-%m-%dT%H:%M:%SZ")"${EMSDK_METADATA}
}
EOF

tar -czf "$ARCHIVE" -C "$STAGING" .
echo "$ARCHIVE"
