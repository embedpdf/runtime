#!/usr/bin/env bash
# Copyright 2026 CloudPDF LTD
# SPDX-License-Identifier: Apache-2.0

# Prints a gn argument of an unpacked runtime archive (package-target.sh), as
# its args.gn has it and without quotes: what the library was built with, such
# as the oldest system it runs on (ios_deployment_target,
# android_ndk_api_level). Fails when the argument is missing.
#
# Usage: archive-arg.sh <unpacked archive> <name>

set -euo pipefail

DIR="${1:-}"
NAME="${2:-}"

if [[ -z "$DIR" || -z "$NAME" ]]; then
  echo "usage: $0 <unpacked archive> <name>" >&2
  exit 1
fi

VALUE="$(sed -n "s/^$NAME=\"\{0,1\}\([^\"]*\)\"\{0,1\}\$/\1/p" "$DIR/args.gn")"
if [[ -z "$VALUE" ]]; then
  echo "no $NAME in $DIR/args.gn" >&2
  exit 1
fi
echo "$VALUE"
