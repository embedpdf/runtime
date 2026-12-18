#!/usr/bin/env bash
# Copyright 2026 CloudPDF LTD
# SPDX-License-Identifier: Apache-2.0

# Builds testing/tools/epdf_run_target.c against a target's packaged archive,
# as an app would, for the oldest system the archive was built for (its
# args.gn), and runs it where this host can:
#   ios-sim-arm64, ios-sim-static-arm64   in a new iOS simulator (macOS);
#   android-x64     on a new Android emulator at that API level (Linux, KVM),
#                   or on the device ANDROID_SERIAL names;
#   darwin-arm64, darwin-static-arm64   on this Mac, if it has Apple silicon;
#   darwin-x64, darwin-static-x64   on this Mac: on Intel, or under Rosetta on
#                   Apple silicon;
#   win32-x64, win32-arm64   on this Windows machine, if it has the target's
#                   CPU, built with its clang and Visual C++ libraries, once
#                   the archive's DLL has passed check_windows_dll;
#   ios-arm64, ios-static-arm64, android-arm64, and the others where they
#                   can't run: linked only,
#                   or a failure with EMBEDPDF_MUST_RUN=1.
#
# A static archive (darwin-static-*, ios-static-*, ios-sim-static-*) is linked
# into the program with the SDK's C++ library and the frameworks the library
# needs, as an app links it.
#
# When EmbedPDFRuntime.xcframework.zip of package-xcframework.sh is in
# PDF_RUNTIME_ARTIFACT_DIR too, it is used the same way, except for a static
# archive, which the XCFramework doesn't hold:
#   ios-*       testing/tools/epdf_run_target.swift is built against the
#               target's slice, and runs in each simulator after the C program;
#   darwin-*    the C program and the Swift program are built against the
#               macOS slice, and run after the C program.
#
# Usage: run-target.sh <target> [<archive>]
#   <archive> defaults to the one libembedpdf-runtime-<target>-*.tar.gz in
#   PDF_RUNTIME_ARTIFACT_DIR (default out/embedpdf-runtime-artifacts).
#
# Env:
#   EMBEDPDF_IOS_RUNTIMES  iOS simulator runtimes to run on, space-separated
#                          versions (e.g. "18.4 26.0"); default: the oldest and
#                          the newest the selected Xcode can use (one run when
#                          there is only one).
#   ANDROID_SERIAL         run on this connected device; no emulator starts.
#   ANDROID_HOME           the Android SDK, for the emulator. It installs the
#                          emulator and the system image when they are missing,
#                          and accepts no licence itself.
#   ANDROID_NDK_ROOT       the NDK to build with; default: the checkout's.
#   EMBEDPDF_BOOT_TIMEOUT  seconds a simulator or emulator gets to boot
#                          (default 600).
#   EMBEDPDF_MUST_RUN      default "0". Set "1" where the program must run, as
#                          on a runner chosen to run the target: a target this
#                          host can only link then fails, with the reason. A
#                          missing simulator runtime, Android SDK, KVM or
#                          emulator fails either way.

set -euo pipefail

SOURCE_DIR="${PDF_RUNTIME_SOURCE_DIR:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
TARGET="${1:-}"
ARCHIVE="${2:-}"
ARTIFACT_DIR="${PDF_RUNTIME_ARTIFACT_DIR:-$SOURCE_DIR/out/embedpdf-runtime-artifacts}"
BOOT_TIMEOUT="${EMBEDPDF_BOOT_TIMEOUT:-600}"
MUST_RUN="${EMBEDPDF_MUST_RUN:-0}"
PROGRAM_SOURCE="$SOURCE_DIR/testing/tools/epdf_run_target.c"
SWIFT_SOURCE="$SOURCE_DIR/testing/tools/epdf_run_target.swift"
XCFRAMEWORK_ZIP="$ARTIFACT_DIR/EmbedPDFRuntime.xcframework.zip"
PDF="$SOURCE_DIR/testing/resources/hello_world.pdf"
EXPECTED_TEXT="Hello, world!"

TARGETS="ios-arm64 ios-sim-arm64 ios-static-arm64 ios-sim-static-arm64 android-arm64 android-x64 darwin-arm64 darwin-x64 darwin-static-arm64 darwin-static-x64 win32-x64 win32-arm64"
if [[ " $TARGETS " != *" $TARGET "* || -z "$TARGET" ]]; then
  echo "usage: $0 <$(tr ' ' '|' <<<"$TARGETS")> [<archive>]" >&2
  exit 1
fi
if [[ "$MUST_RUN" != 0 && "$MUST_RUN" != 1 ]]; then
  echo "EMBEDPDF_MUST_RUN is 0 or 1, not '$MUST_RUN'" >&2
  exit 1
fi

if [[ -z "$ARCHIVE" ]]; then
  shopt -s nullglob
  archives=("$ARTIFACT_DIR/libembedpdf-runtime-$TARGET-"*.tar.gz)
  shopt -u nullglob
  if ((${#archives[@]} != 1)); then
    echo "expected one archive for $TARGET in $ARTIFACT_DIR, found ${#archives[@]}" >&2
    exit 1
  fi
  ARCHIVE="${archives[0]}"
fi

WORK="$SOURCE_DIR/out/embedpdf-runtime-run/$TARGET"
PACKAGE="$WORK/package"
rm -rf "$WORK"
mkdir -p "$PACKAGE"
tar -xzf "$ARCHIVE" -C "$PACKAGE"
echo "archive: $ARCHIVE"

# The program sits next to lib/, as in an app bundle. On Windows it sits next
# to the library in bin/, where Windows looks first, and links with the import
# library.
PROGRAM="$PACKAGE/epdf_run_target"
LIBRARY=(-L "$PACKAGE/lib" -lembedpdf)
if [[ "$TARGET" == win32-* ]]; then
  PROGRAM="$PACKAGE/bin/epdf_run_target.exe"
  LIBRARY=("$PACKAGE/lib/embedpdf.dll.lib")
fi
# A static archive leaves the C++ library and the system frameworks to the
# app's link (rule static-apple-targets).
STATIC=""
case "$TARGET" in
  darwin-static-*)
    STATIC=1
    LIBRARY+=(-lc++ -framework AppKit -framework CoreFoundation -framework CoreGraphics)
    ;;
  ios-static-* | ios-sim-static-*)
    STATIC=1
    LIBRARY+=(-lc++ -framework CoreFoundation -framework CoreGraphics)
    ;;
esac
# The XCFramework holds the shared libraries; a static archive has no slice.
if [[ -n "$STATIC" ]]; then
  XCFRAMEWORK_ZIP=""
fi
CFLAGS=(-std=c11 -O1 -Wall -I "$PACKAGE/include" "$PROGRAM_SOURCE"
  "${LIBRARY[@]}" -o "$PROGRAM")

# A gn argument of the archive's args.gn, without quotes.
archive_arg() {
  "$SOURCE_DIR/scripts/embedpdf-runtime/archive-arg.sh" "$PACKAGE" "$1"
}

# Runs a command and stops it after $1 seconds. The watchdog stops its own
# sleep when it is told to stop, so nothing is left running.
with_timeout() {
  local seconds="$1"
  shift
  "$@" &
  local pid=$!
  (
    sleeper=""
    trap 'kill "$sleeper" 2>/dev/null; exit 0' TERM
    sleep "$seconds" &
    sleeper=$!
    wait "$sleeper"
    echo "timed out after ${seconds}s: $*" >&2
    kill "$pid" 2>/dev/null
  ) &
  local watchdog=$!
  local status=0
  wait "$pid" || status=$?
  kill "$watchdog" 2>/dev/null || true
  wait "$watchdog" 2>/dev/null || true
  return "$status"
}

# The program is linked and this host can't run it, for the reason $1: linked
# only, or a failure with EMBEDPDF_MUST_RUN=1.
linked_only() {
  if [[ "$MUST_RUN" == 1 ]]; then
    echo "$TARGET must run (EMBEDPDF_MUST_RUN=1), but $1" >&2
    return 1
  fi
  echo "$TARGET linked only: $1"
}

run_ios() {
  local floor
  floor="$(archive_arg ios_deployment_target)"
  local sdk=iphoneos
  local triple="arm64-apple-ios$floor"
  if [[ "$TARGET" == ios-sim-* ]]; then
    sdk=iphonesimulator
    triple+="-simulator"
  fi
  # -fatal_warnings: the linker warns when the library needs a newer iOS than
  # the floor.
  xcrun --sdk "$sdk" clang -target "$triple" "${CFLAGS[@]}" \
    -Wl,-rpath,@executable_path/lib -Wl,-fatal_warnings
  echo "linked for $triple"
  local swift_program=""
  if [[ -f "$XCFRAMEWORK_ZIP" ]]; then
    swift_program="$WORK/swift/epdf_run_target_swift"
    build_swift "$sdk" "$triple" "$swift_program"
  elif [[ -n "$STATIC" ]]; then
    echo "a static archive: no XCFramework slice"
  else
    echo "no $(basename "$XCFRAMEWORK_ZIP") in $ARTIFACT_DIR: the archive only"
  fi
  if [[ "$TARGET" == ios-arm64 || "$TARGET" == ios-static-arm64 ]]; then
    linked_only "run-target.sh runs nothing on an iOS device"
    return 0
  fi

  # The runtimes the selected Xcode can use, oldest first. Each line: runtime
  # identifier, version, an iPhone device type it supports.
  local runtimes
  runtimes="$(xcrun simctl list runtimes --json | python3 -c '
import json, sys
wanted = sys.argv[1].split()
runtimes = sorted((r for r in json.load(sys.stdin)["runtimes"]
                   if r.get("platform") == "iOS" and r.get("isAvailable")),
                  key=lambda r: [int(p) for p in r["version"].split(".")])
if not wanted:
  runtimes = runtimes[:1] + runtimes[1:][-1:]
for want in wanted:
  if not any(r["version"] == want or r["identifier"] == want for r in runtimes):
    sys.exit("no iOS simulator runtime %s installed" % want)
for r in runtimes:
  if wanted and r["version"] not in wanted and r["identifier"] not in wanted:
    continue
  phones = [d["identifier"] for d in r.get("supportedDeviceTypes", [])
            if d.get("productFamily") == "iPhone"]
  if not phones:
    sys.exit("runtime %s supports no iPhone" % r["identifier"])
  print(r["identifier"], r["version"], phones[0])
' "${EMBEDPDF_IOS_RUNTIMES:-}")"
  if [[ -z "$runtimes" ]]; then
    echo "no iOS simulator runtime installed" >&2
    return 1
  fi
  local versions
  versions="$(cut -d' ' -f2 <<<"$runtimes" | paste -sd' ' -)"
  if [[ -n "${EMBEDPDF_IOS_RUNTIMES:-}" ]]; then
    echo "simulator runtimes (EMBEDPDF_IOS_RUNTIMES): $versions"
  else
    echo "simulator runtimes (the oldest and the newest available): $versions"
  fi

  local runtime version device_type
  local -a ran=()
  while read -r runtime version device_type; do
    local udid
    udid="$(xcrun simctl create "embedpdf-run-target-$$" "$device_type" "$runtime")"
    CREATED_SIMULATORS+=("$udid")
    echo "simulator: iOS $version ($runtime), $device_type, $udid"
    with_timeout "$BOOT_TIMEOUT" xcrun simctl bootstatus "$udid" -b >/dev/null
    xcrun simctl spawn "$udid" "$PROGRAM" "$PDF" "$EXPECTED_TEXT"
    if [[ -n "$swift_program" ]]; then
      xcrun simctl spawn "$udid" "$swift_program" "$PDF" "$EXPECTED_TEXT"
    fi
    xcrun simctl shutdown "$udid"
    ran+=("$version")
  done <<<"$runtimes"
  echo "ran on iOS ${ran[*]}"
}

# Unzips EmbedPDFRuntime.xcframework.zip and sets FRAMEWORK to the target's
# EmbedPDFRuntime.framework in it, which must be of the archive's commit.
FRAMEWORK=""
unzip_framework() {
  local unzipped="$WORK/xcframework"
  mkdir -p "$unzipped"
  unzip -q "$XCFRAMEWORK_ZIP" -d "$unzipped"
  local xcframework="$unzipped/EmbedPDFRuntime.xcframework"
  local platform=ios variant="" arch=arm64
  case "$TARGET" in
    ios-sim-*) variant=simulator ;;
    darwin-arm64) platform=macos ;;
    darwin-x64) platform=macos arch=x86_64 ;;
  esac
  local slice
  slice="$(python3 -c '
import plistlib, sys
path, platform, variant, arch = sys.argv[1:]
with open(path, "rb") as f:
  libraries = plistlib.load(f)["AvailableLibraries"]
for library in libraries:
  if (library["SupportedPlatform"] == platform and
      library.get("SupportedPlatformVariant", "") == variant and
      arch in library["SupportedArchitectures"]):
    print(library["LibraryIdentifier"])
    break
else:
  sys.exit("no %s %s slice for %s in %s" % (platform, variant or "device", arch, path))
' "$xcframework/Info.plist" "$platform" "$variant" "$arch")"
  FRAMEWORK="$xcframework/$slice/EmbedPDFRuntime.framework"

  # The package must be of the archive's commit.
  local commit built
  commit="$(python3 "$SOURCE_DIR/scripts/embedpdf-runtime/release-file-commit.py" \
    "$XCFRAMEWORK_ZIP")"
  built="$(python3 "$SOURCE_DIR/scripts/embedpdf-runtime/release-file-commit.py" "$ARCHIVE")"
  if [[ "$commit" != "$built" ]]; then
    echo "$(basename "$XCFRAMEWORK_ZIP") is of $commit, the archive of $built" >&2
    return 1
  fi
}

# Builds testing/tools/epdf_run_target.swift ($3) against the target's slice
# of EmbedPDFRuntime.xcframework.zip, for the SDK $1 and the triple $2. The
# framework is copied to Frameworks/ next to the program, as in an app.
build_swift() {
  local sdk="$1" triple="$2" program="$3"
  if [[ -z "$FRAMEWORK" ]]; then
    unzip_framework
  fi
  local slice_dir
  slice_dir="$(dirname "$FRAMEWORK")"
  mkdir -p "$(dirname "$program")/Frameworks"
  cp -R "$FRAMEWORK" "$(dirname "$program")/Frameworks/"
  xcrun --sdk "$sdk" swiftc -target "$triple" -F "$slice_dir" \
    -Xlinker -rpath -Xlinker @executable_path/Frameworks -Xlinker -fatal_warnings \
    -o "$program" "$SWIFT_SOURCE"
  echo "linked $(basename "$program") for $triple against $(basename "$XCFRAMEWORK_ZIP") ($(basename "$slice_dir"))"
}

run_macos() {
  local floor arch
  floor="$(archive_arg mac_deployment_target)"
  case "$TARGET" in
    darwin-arm64 | darwin-static-arm64) arch=arm64 ;;
    darwin-x64 | darwin-static-x64) arch=x86_64 ;;
  esac
  local triple="$arch-apple-macos$floor"
  # -fatal_warnings: the linker warns when the library needs a newer macOS
  # than the floor.
  xcrun --sdk macosx clang -target "$triple" "${CFLAGS[@]}" \
    -Wl,-rpath,@executable_path/lib -Wl,-fatal_warnings
  echo "linked for $triple"
  local programs=("$PROGRAM")
  if [[ -f "$XCFRAMEWORK_ZIP" ]]; then
    # Both programs next to Frameworks/, as in an app.
    local app="$WORK/app"
    build_swift macosx "$triple" "$app/epdf_run_target_swift"
    xcrun --sdk macosx clang -target "$triple" -std=c11 -O1 -Wall \
      -I "$FRAMEWORK/Headers" "$PROGRAM_SOURCE" -F "$(dirname "$FRAMEWORK")" \
      -framework EmbedPDFRuntime -Wl,-rpath,@executable_path/Frameworks \
      -Wl,-fatal_warnings -o "$app/epdf_run_target"
    echo "linked epdf_run_target for $triple against $(basename "$XCFRAMEWORK_ZIP")"
    programs+=("$app/epdf_run_target" "$app/epdf_run_target_swift")
  elif [[ -n "$STATIC" ]]; then
    echo "a static archive: no XCFramework slice"
  else
    echo "no $(basename "$XCFRAMEWORK_ZIP") in $ARTIFACT_DIR: the archive only"
  fi

  # An x86_64 program runs on an Intel Mac, and under Rosetta on Apple
  # silicon; an arm64 one on Apple silicon only.
  local translate=""
  if [[ "$arch" != "$(uname -m)" ]]; then
    if [[ "$arch" == x86_64 ]] && arch -x86_64 /usr/bin/true 2>/dev/null; then
      translate=1
      echo "running under Rosetta"
    else
      linked_only "this $(uname -m) Mac has no way to run $arch"
      return 0
    fi
  fi
  local program
  for program in "${programs[@]}"; do
    if [[ -n "$translate" ]]; then
      arch -x86_64 "$program" "$PDF" "$EXPECTED_TEXT"
    else
      "$program" "$PDF" "$EXPECTED_TEXT"
    fi
  done
}

# A path as a Windows program takes it (D:/a/...) under Git Bash; unchanged
# elsewhere.
native_path() {
  if command -v cygpath >/dev/null; then
    cygpath -m "$1"
  else
    printf '%s\n' "$1"
  fi
}

# The DLLs a Windows library may import: Windows' own. A library that imports
# another, such as the Visual C++ runtime's, needs it installed next to every
# app that ships the library.
WINDOWS_IMPORTS="advapi32.dll bcrypt.dll gdi32.dll kernel32.dll user32.dll"

# The archive's DLL must be for the machine $1 (llvm-objdump's name for it)
# and import nothing but WINDOWS_IMPORTS. It is read with the llvm-objdump
# that comes with the clang on PATH.
check_windows_dll() {
  local machine="$1" dll="$PACKAGE/bin/embedpdf.dll" clang objdump
  if ! clang="$(command -v clang)"; then
    echo "$TARGET needs clang on PATH" >&2
    return 1
  fi
  objdump="$(dirname "$clang")/llvm-objdump"
  if [[ ! -x "$objdump" && ! -x "$objdump.exe" ]]; then
    echo "no llvm-objdump next to $clang: the check of embedpdf.dll's machine and" \
      "imports needs it" >&2
    return 1
  fi
  local architecture
  architecture="$("$objdump" -f "$dll" | tr -d '\r' | awk '$1 == "architecture:" { print $2 }')"
  if [[ "$architecture" != "$machine" ]]; then
    echo "$dll is for '$architecture', not $machine ($TARGET)" >&2
    return 1
  fi
  local imports import others=""
  imports="$("$objdump" -p "$dll" | tr -d '\r' |
    awk '$1 == "DLL" && $2 == "Name:" { print tolower($3) }' | LC_ALL=C sort -u)"
  while read -r import; do
    if [[ " $WINDOWS_IMPORTS " != *" $import "* ]]; then
      others+=" $import"
    fi
  done <<<"$imports"
  if [[ -n "$others" ]]; then
    echo "$dll imports$others. It may import only $WINDOWS_IMPORTS, so that an" \
      "app that ships it needs no Visual C++ runtime installed" >&2
    return 1
  fi
  echo "embedpdf.dll: $architecture, imports $(paste -sd' ' - <<<"$imports"): no" \
    "Visual C++ runtime to install"
}

# This Windows machine's own CPU: the IMAGE_FILE_MACHINE value IsWow64Process2
# gives for the host, in hex. A process under emulation is told the emulated
# CPU, by GetNativeSystemInfo too, and so by Windows PowerShell's
# OSArchitecture: on the Arm64 runner that said X64. IsWow64Process2 gives
# the host's, whatever this shell and PowerShell run as. The script holds no
# double quote, which the Windows command line would take apart ([char]34 is
# one), and Git Bash is told to leave it as it is.
native_machine() {
  local script
  script="$(tr '\n' ' ' <<'EOF'
$ErrorActionPreference = 'Stop';
Add-Type -Namespace EmbedPDF -Name Machine -MemberDefinition ('[DllImport({0}kernel32.dll{0})]
  public static extern bool IsWow64Process2(IntPtr process, out ushort processMachine,
  out ushort nativeMachine);' -f [char]34);
[UInt16]$process = 0;
[UInt16]$native = 0;
if (-not [EmbedPDF.Machine]::IsWow64Process2(
    [System.Diagnostics.Process]::GetCurrentProcess().Handle, [ref]$process, [ref]$native)) {
  exit 1
};
'{0:X4}' -f $native
EOF
)"
  MSYS2_ARG_CONV_EXCL='*' powershell.exe -NoProfile -NonInteractive -Command "$script" |
    tr -d '\r'
}

# The name of an IMAGE_FILE_MACHINE value in hex.
machine_name() {
  case "$1" in
    8664) echo x64 ;;
    AA64) echo Arm64 ;;
    014C) echo x86 ;;
    *) echo "machine 0x$1" ;;
  esac
}

run_windows() {
  local triple machine cpu
  case "$TARGET" in
    win32-x64) triple=x86_64-pc-windows-msvc machine=x86_64 cpu=8664 ;;
    win32-arm64) triple=aarch64-pc-windows-msvc machine=aarch64 cpu=AA64 ;;
  esac
  check_windows_dll "$machine"
  if ! command -v cygpath >/dev/null; then
    echo "$TARGET builds with the Visual C++ libraries: run it on Windows, in Git Bash" >&2
    return 1
  fi
  clang --target="$triple" -D_CRT_SECURE_NO_WARNINGS "${CFLAGS[@]}"
  echo "linked for $triple with $(clang --version | head -n 1)"
  local native
  if ! native="$(native_machine)" || [[ ! "$native" =~ ^[0-9A-F]{4}$ ]]; then
    echo "powershell.exe gave no CPU for this machine (IsWow64Process2): '$native'" >&2
    return 1
  fi
  echo "this machine's CPU: $(machine_name "$native") (IsWow64Process2: $native)"
  if [[ "$native" == "$cpu" ]]; then
    "$PROGRAM" "$(native_path "$PDF")" "$EXPECTED_TEXT"
  else
    linked_only "this machine's CPU is $(machine_name "$native"), not $(machine_name "$cpu")"
  fi
}

remove_simulators() {
  local udid
  for udid in "${CREATED_SIMULATORS[@]}"; do
    xcrun simctl shutdown "$udid" >/dev/null 2>&1 || true
    xcrun simctl delete "$udid" >/dev/null 2>&1 || true
  done
}

run_android() {
  local floor abi
  floor="$(archive_arg android_ndk_api_level)"
  case "$TARGET" in
    android-arm64) abi=aarch64 ;;
    android-x64) abi=x86_64 ;;
  esac
  local ndk="${ANDROID_NDK_ROOT:-$SOURCE_DIR/third_party/android_toolchain/ndk}"
  local prebuilt="" dir
  for dir in "$ndk"/toolchains/llvm/prebuilt/*/; do
    if [[ -d "$dir" ]]; then
      prebuilt="${dir%/}"
      break
    fi
  done
  if [[ -z "$prebuilt" ]]; then
    echo "no NDK at $ndk; set ANDROID_NDK_ROOT" >&2
    return 1
  fi
  # The checkout's NDK has no compiler: the build uses the checkout's clang
  # with the NDK's sysroot, and so does this (with the build's
  # --unwindlib=none; this C program needs no unwinder).
  local cc=("$prebuilt/bin/clang")
  if [[ ! -x "$prebuilt/bin/clang" ]]; then
    cc=("$SOURCE_DIR/third_party/llvm-build/Release+Asserts/bin/clang"
      "--sysroot=$prebuilt/sysroot" --unwindlib=none)
  fi
  # The library's own imports are checked too: every symbol it needs from
  # libc, libm, libdl and liblog must exist at the floor's API level, unless
  # it is a weak reference.
  "${cc[@]}" --target="$abi-linux-android$floor" -fuse-ld=lld "${CFLAGS[@]}" \
    -llog -lm -ldl -Wl,--no-allow-shlib-undefined -Wl,--fatal-warnings
  echo "linked for $abi-linux-android$floor with ${cc[*]}"
  if [[ "$TARGET" == android-arm64 ]]; then
    linked_only "run-target.sh runs nothing on an arm64 Android device"
    return 0
  fi

  local sdk="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-}}"
  if ! command -v adb >/dev/null && [[ -x "$sdk/platform-tools/adb" ]]; then
    PATH="$sdk/platform-tools:$PATH"
  fi
  if [[ -z "${ANDROID_SERIAL:-}" ]]; then
    start_emulator "$floor"
  fi
  local device_api
  device_api="$(adb shell getprop ro.build.version.sdk | tr -d '\r')"
  echo "device: $ANDROID_SERIAL, API level $device_api, $(adb shell getprop ro.product.cpu.abi | tr -d '\r')"

  local dir=/data/local/tmp/embedpdf-run-target
  adb shell rm -rf "$dir"
  adb shell mkdir -p "$dir"
  adb push "$PROGRAM" "$PACKAGE/lib/libembedpdf.so" "$PDF" "$dir/" >/dev/null
  adb shell chmod 755 "$dir/epdf_run_target"
  local output status=0
  output="$(adb shell "cd $dir && LD_LIBRARY_PATH=$dir ./epdf_run_target hello_world.pdf '$EXPECTED_TEXT'")" ||
    status=$?
  printf '%s\n' "$output" | tr -d '\r'
  adb shell rm -rf "$dir"
  # adb passes the exit code on from Android 7 (API level 24) on; the last
  # line is checked as well.
  if ((status != 0)) || [[ "$(printf '%s\n' "$output" | tr -d '\r' | tail -n 1)" != "epdf_run_target: ok" ]]; then
    return 1
  fi
}

start_emulator() {
  local api="$1"
  local sdk="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-}}"
  if [[ -z "$sdk" ]]; then
    echo "no Android device (ANDROID_SERIAL) and no Android SDK (ANDROID_HOME)" >&2
    return 1
  fi
  if [[ ! -w /dev/kvm ]]; then
    echo "/dev/kvm is missing or not writable: the emulator needs KVM" >&2
    return 1
  fi
  if ! command -v adb >/dev/null; then
    echo "no adb: install platform-tools in $sdk" >&2
    return 1
  fi
  local image="system-images;android-$api;default;x86_64"
  local image_dir="$sdk/system-images/android-$api/default/x86_64"
  if [[ ! -x "$sdk/emulator/emulator" || ! -d "$image_dir" ]]; then
    # stdin is empty: a licence not yet accepted on this machine stops here.
    "$sdk/cmdline-tools/latest/bin/sdkmanager" --install emulator "$image" </dev/null
  fi
  if [[ ! -x "$sdk/emulator/emulator" || ! -d "$image_dir" ]]; then
    echo "the emulator or $image is not installed" >&2
    return 1
  fi
  # The emulator takes console port 5554, so its serial is emulator-5554. One
  # already running there is someone else's: never run on it or stop it.
  local devices
  devices="$(adb devices)"
  if grep -q '^emulator-5554[[:space:]]' <<<"$devices"; then
    echo "an emulator is already running as emulator-5554: stop it, or set" \
      "ANDROID_SERIAL to run on a device" >&2
    return 1
  fi

  # The AVD goes in this run's own folder, which avdmanager, the emulator and
  # the cleanup all read first (ANDROID_AVD_HOME). Left to their defaults they
  # can disagree (avdmanager also looks at XDG_CONFIG_HOME, the emulator does
  # not): on GitHub's Ubuntu runner the emulator found no AVD where avdmanager
  # had made it. avdmanager ignores the variable unless the folder exists.
  export ANDROID_AVD_HOME="$WORK/avd"
  mkdir -p "$ANDROID_AVD_HOME"
  AVDMANAGER="$sdk/cmdline-tools/latest/bin/avdmanager"
  AVD_CREATED=1
  if ! echo no | "$AVDMANAGER" create avd --force --name "$AVD" --package "$image" \
    >"$WORK/avdmanager.log" 2>&1 || [[ ! -f "$ANDROID_AVD_HOME/$AVD.ini" ]]; then
    echo "avdmanager did not create $AVD in $ANDROID_AVD_HOME:" >&2
    cat "$WORK/avdmanager.log" >&2
    "$AVDMANAGER" list avd </dev/null >&2 || true
    return 1
  fi

  export ANDROID_SERIAL=emulator-5554
  "$sdk/emulator/emulator" -avd "$AVD" -port 5554 -no-window \
    -no-audio -no-boot-anim -no-snapshot -gpu swiftshader_indirect -accel on \
    >"$WORK/emulator.log" 2>&1 &
  EMULATOR_PID=$!
  echo "emulator: $image, pid $EMULATOR_PID, log $WORK/emulator.log"

  local deadline=$((SECONDS + BOOT_TIMEOUT))
  until [[ "$(adb shell getprop sys.boot_completed 2>/dev/null | tr -d '\r')" == 1 ]]; do
    if ! kill -0 "$EMULATOR_PID" 2>/dev/null; then
      echo "the emulator stopped while booting:" >&2
      tail -n 40 "$WORK/emulator.log" >&2
      return 1
    fi
    if ((SECONDS >= deadline)); then
      echo "the emulator did not boot in ${BOOT_TIMEOUT}s:" >&2
      tail -n 40 "$WORK/emulator.log" >&2
      return 1
    fi
    sleep 5
  done
  echo "emulator booted in $((SECONDS - deadline + BOOT_TIMEOUT))s"
}

stop_emulator() {
  if [[ -n "${EMULATOR_PID:-}" ]]; then
    adb emu kill >/dev/null 2>&1 || true
    kill "$EMULATOR_PID" 2>/dev/null || true
    wait "$EMULATOR_PID" 2>/dev/null || true
  fi
  if ((AVD_CREATED)); then
    "$AVDMANAGER" delete avd --name "$AVD" </dev/null >/dev/null 2>&1 || true
  fi
}

CREATED_SIMULATORS=()
EMULATOR_PID=""
AVD=embedpdf-run-target
AVDMANAGER=""
AVD_CREATED=0
cleanup() {
  if ((${#CREATED_SIMULATORS[@]})); then
    remove_simulators
  fi
  stop_emulator
}
trap cleanup EXIT

case "$TARGET" in
  ios-*) run_ios ;;
  android-*) run_android ;;
  darwin-*) run_macos ;;
  win32-*) run_windows ;;
esac
echo "run-target: $TARGET ok"
