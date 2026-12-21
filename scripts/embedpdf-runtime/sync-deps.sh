#!/usr/bin/env bash
# Copyright 2026 CloudPDF LTD
# SPDX-License-Identifier: Apache-2.0

set -euo pipefail

SOURCE_DIR="${PDF_RUNTIME_SOURCE_DIR:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
WORKSPACE_DIR="$(cd "$SOURCE_DIR/.." && pwd)"
SOLUTION_NAME="$(basename "$SOURCE_DIR")"
FORK_URL="${PDF_RUNTIME_FORK_URL:-https://github.com/embedpdf/runtime.git}"
REF="${PDF_RUNTIME_REF:-HEAD}"
TARGET_OS_LIST="${PDF_RUNTIME_TARGET_OS_LIST:-}"

write_target_os() {
  local first=true

  printf 'target_os = ['
  for target_os in $TARGET_OS_LIST; do
    if [[ "$first" == true ]]; then
      first=false
    else
      printf ','
    fi
    printf ' "%s"' "$target_os"
  done
  printf ' ]\n'
}

cat > "$WORKSPACE_DIR/.gclient" <<EOF
solutions = [
  { "name": "$SOLUTION_NAME",
    "url":  "$FORK_URL",
    "deps_file": "DEPS",
    "managed": False,
    "custom_vars": {
      "checkout_configuration": "small",
      # The runtime builds without Rust (ledger rule rust-free-build).
      "checkout_rust": False,
    },
  },
]
EOF

if [[ -n "$TARGET_OS_LIST" ]]; then
  write_target_os >> "$WORKSPACE_DIR/.gclient"
fi

(
  cd "$SOURCE_DIR"
  gclient sync -r "$REF" --no-history --shallow
)
