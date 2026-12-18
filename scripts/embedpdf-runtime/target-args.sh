#!/usr/bin/env bash
# Copyright 2026 CloudPDF LTD
# SPDX-License-Identifier: Apache-2.0

# Prints the args.gn of a runtime target. build-target.sh writes it to the
# target's out folder; tests/target-args.test.sh checks it without a build.

set -euo pipefail

TARGET="${1:-}"
PDF_IS_COMPLETE_LIB=true
# EmbedPDF: thread-confined runtime. Off by default; enabled per-target below
# for the native server builds. wasm isolates globals per-instance, so it stays
# off there.
EMBEDPDF_TLS_GLOBALS=false

# The oldest systems the app libraries are built for. Each is set here and
# nowhere else.
IOS_DEPLOYMENT_TARGET="17.0"
ANDROID_API_LEVEL=29
MAC_DEPLOYMENT_TARGET="13.0"

if [[ -z "$TARGET" ]]; then
  echo "usage: $0 <target>" >&2
  exit 1
fi

case "$TARGET" in
  wasm32 | wasm32-eh)
    # wasm32-eh's exception handling is in its emscripten config
    # (patches/embedpdf-runtime/wasm/config-eh.gn, rule wasm-exceptions), not
    # in its gn args: they are wasm32's.
    GN_TARGET_OS="emscripten"
    GN_TARGET_CPU="wasm"
    # No libyuv: emsdk 3.1.72's clang crashes on its WASM SIMD rows
    # (I422ToARGBRow_WASMSIMD, from the Oct 27 2026 roll). PDFium keeps its
    # own loops for pdf_use_libyuv=false; they write the same colors, and
    # leave the unused byte of a BGRx pixel as it was instead of 0xFF.
    EXTRA_ARGS=$'\nis_clang=false\nuse_custom_libcxx=false\npdf_use_libyuv=false'
    # build/ reads the macOS SDK whenever the host is a Mac (gn_logs.gni), but
    # PDFium's build_overrides/build.gni decides use_system_xcode only for mac
    # and iOS targets.
    if [[ "$(uname -s)" == "Darwin" ]]; then
      EXTRA_ARGS+=$'\nuse_system_xcode=true'
    fi
    ;;
  darwin-arm64 | darwin-x64 | darwin-static-arm64 | darwin-static-x64)
    # mac_deployment_target is also //build's default: stated here, the floor
    # is ours, and the archive's args.gn names it for package-xcframework.sh
    # and run-target.sh.
    GN_TARGET_OS="mac"
    GN_TARGET_CPU="${TARGET##*-}"
    PDF_IS_COMPLETE_LIB=false
    EXTRA_ARGS=$'\nmac_deployment_target="'"$MAC_DEPLOYMENT_TARGET"'"'
    # The static targets (rule static-apple-targets): the complete static
    # library, built against the SDK's C++ library, which the app links.
    # Chromium's lives in its own namespace (std::__Cr) and stays out of the
    # archive, which no app could then link.
    if [[ "$TARGET" == *-static-* ]]; then
      PDF_IS_COMPLETE_LIB=true
      EXTRA_ARGS+=$'\nuse_custom_libcxx=false'
    fi
    ;;
  linux-x64)
    GN_TARGET_OS="linux"
    GN_TARGET_CPU="x64"
    PDF_IS_COMPLETE_LIB=false
    ;;
  linux-arm64)
    GN_TARGET_OS="linux"
    GN_TARGET_CPU="arm64"
    PDF_IS_COMPLETE_LIB=false
    EXTRA_ARGS=$'\narm_control_flow_integrity="none"'
    ;;
  linuxmusl-x64)
    GN_TARGET_OS="linux"
    GN_TARGET_CPU="x64"
    EXTRA_ARGS=$'\nis_musl=true\nis_clang=false\nuse_sysroot=false\nuse_custom_libcxx=false\nuse_custom_libcxx_for_host=false\nuse_glib=false'
    ;;
  linuxmusl-arm64)
    GN_TARGET_OS="linux"
    GN_TARGET_CPU="arm64"
    # No libyuv: its arm64 sources use dot-product, SVE2 and SME instructions,
    # and the musl GCC toolchain's assembler rejects them. PDFium keeps its own
    # loops for pdf_use_libyuv=false.
    EXTRA_ARGS=$'\nis_musl=true\nis_clang=false\nuse_sysroot=false\nuse_custom_libcxx=false\nuse_custom_libcxx_for_host=false\nuse_glib=false\npdf_use_libyuv=false'
    ;;
  win32-x64)
    GN_TARGET_OS="win"
    GN_TARGET_CPU="x64"
    PDF_IS_COMPLETE_LIB=false
    ;;
  win32-arm64)
    GN_TARGET_OS="win"
    GN_TARGET_CPU="arm64"
    PDF_IS_COMPLETE_LIB=false
    ;;
  ios-arm64 | ios-sim-arm64 | ios-static-arm64 | ios-sim-static-arm64)
    # A shared library, like the desktop targets: Chromium's C++ library is
    # linked in, and only the C API is exported (rule runtime-exports). The
    # static targets differ at the end.
    GN_TARGET_OS="ios"
    GN_TARGET_CPU="arm64"
    PDF_IS_COMPLETE_LIB=false
    IOS_ENVIRONMENT="device"
    if [[ "$TARGET" == ios-sim-* ]]; then
      IOS_ENVIRONMENT="simulator"
    fi
    # use_blink=true: PDFium decodes JPEG with libjpeg_turbo, whose BUILD.gn
    # asserts use_blink, and build/config/features.gni turns it off for iOS.
    # The library is the same without it (docs/embedpdf/fork-ledger.md, rule
    # mobile-targets). No signing: an app signs the library when it embeds it.
    EXTRA_ARGS=$'\ntarget_environment="'"$IOS_ENVIRONMENT"$'"\nios_deployment_target="'"$IOS_DEPLOYMENT_TARGET"$'"\nios_enable_code_signing=false\nuse_blink=true'
    # The static targets: as for darwin-static-* above.
    if [[ "$TARGET" == *-static-* ]]; then
      PDF_IS_COMPLETE_LIB=true
      EXTRA_ARGS+=$'\nuse_custom_libcxx=false'
    fi
    ;;
  android-arm64 | android-x64)
    # A shared library, like the desktop targets: Chromium's C++ library is
    # linked in, and only the C API is exported (rule runtime-exports).
    # android_ndk_api_level sets the compiler's --target=<abi><level>.
    GN_TARGET_OS="android"
    GN_TARGET_CPU="${TARGET#android-}"
    PDF_IS_COMPLETE_LIB=false
    EXTRA_ARGS=$'\nandroid_ndk_api_level='"$ANDROID_API_LEVEL"
    ;;
  *)
    echo "unknown target: $TARGET" >&2
    exit 1
    ;;
esac

# EmbedPDF: enable per-thread PDFium globals for the native server targets so
# the server worker pool can render in parallel in-process. wasm stays off
# (each instance already isolates globals via its own linear memory).
if [[ "$TARGET" != wasm32* ]]; then
  EMBEDPDF_TLS_GLOBALS=true
fi

# pdf_enable_brotli=false: /BrotliDecode needs a config at start-up, and
# EPDF_InitThread passes none, so the decoder (about 165 KB) would never run.
cat <<EOF
is_debug=false
treat_warnings_as_errors=false
pdf_use_skia=false
pdf_enable_xfa=false
pdf_enable_v8=false
is_component_build=false
clang_use_chrome_plugins=false
pdf_is_standalone=true
use_debug_fission=false
pdf_is_complete_lib=$PDF_IS_COMPLETE_LIB
pdf_use_partition_alloc=false
pdf_enable_brotli=false
embedpdf_thread_local_globals=$EMBEDPDF_TLS_GLOBALS
symbol_level=0
target_os="$GN_TARGET_OS"
target_cpu="$GN_TARGET_CPU"${EXTRA_ARGS:-}
EOF
