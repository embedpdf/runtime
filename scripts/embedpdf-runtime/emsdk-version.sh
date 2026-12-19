#!/usr/bin/env bash
# Copyright 2026 CloudPDF LTD
# SPDX-License-Identifier: Apache-2.0

# The emsdk each wasm target builds with, set here and nowhere else
# (docs/embedpdf/fork-ledger.md, rule wasm-exceptions). The release workflow
# installs it, build-target.sh checks it, and package-target.sh writes it into
# the archive's BUILD-METADATA.json.
#
# Usage:
#   emsdk-version.sh <target>          the target's emsdk; nothing for a
#                                      target that isn't wasm
#   emsdk-version.sh --check <target>  fails unless the emsdk in
#                                      third_party/emsdk is the target's

set -euo pipefail

SOURCE_DIR="${PDF_RUNTIME_SOURCE_DIR:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"

CHECK=false
if [[ "${1:-}" == "--check" ]]; then
  CHECK=true
  shift
fi
TARGET="${1:-}"
if [[ -z "$TARGET" ]]; then
  echo "usage: $0 [--check] <target>" >&2
  exit 1
fi

case "$TARGET" in
  wasm32) VERSION="3.1.72" ;;
  wasm32-eh) VERSION="4.0.0" ;;
  wasm32*)
    echo "no emsdk for $TARGET in $0" >&2
    exit 1
    ;;
  *) VERSION="" ;;
esac

if [[ "$CHECK" == false ]]; then
  if [[ -n "$VERSION" ]]; then
    echo "$VERSION"
  fi
  exit 0
fi
if [[ -z "$VERSION" ]]; then
  exit 0
fi

# //build's wasm toolchain runs the emscripten in third_party/emsdk, whatever
# version is active there. Installing one is left to the caller: it downloads.
VERSION_FILE="$SOURCE_DIR/third_party/emsdk/upstream/emscripten/emscripten-version.txt"
ACTIVE=""
if [[ -f "$VERSION_FILE" ]]; then
  ACTIVE="$(tr -d '"[:space:]' < "$VERSION_FILE")"
fi
if [[ "$ACTIVE" != "$VERSION" ]]; then
  echo "$TARGET builds with emsdk $VERSION, and third_party/emsdk has ${ACTIVE:-none}:" >&2
  echo "  third_party/emsdk/emsdk install $VERSION" >&2
  echo "  third_party/emsdk/emsdk activate $VERSION" >&2
  exit 1
fi
