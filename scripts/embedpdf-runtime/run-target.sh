#!/usr/bin/env bash
# Copyright 2026 CloudPDF LTD
# SPDX-License-Identifier: Apache-2.0

# Builds testing/tools/epdf_run_target.c against a phone target's packaged
# archive, as an app would, for the oldest system the archive was built for
# (its args.gn), and runs it where this host can:
#   ios-sim-arm64   in a new iOS simulator (macOS);
#   android-x64     on a new Android emulator at that API level (Linux, KVM),
#                   or on the device ANDROID_SERIAL names;
#   ios-arm64, android-arm64   linked only.
#
# When EmbedPDFRuntime.xcframework.zip of package-xcframework.sh is in
# PDF_RUNTIME_ARTIFACT_DIR too, ios-* use it the same way:
# testing/tools/epdf_run_target.swift is built against the target's slice, and
# runs in each simulator after the C program.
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

set -euo pipefail

SOURCE_DIR="${PDF_RUNTIME_SOURCE_DIR:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
TARGET="${1:-}"
ARCHIVE="${2:-}"
ARTIFACT_DIR="${PDF_RUNTIME_ARTIFACT_DIR:-$SOURCE_DIR/out/embedpdf-runtime-artifacts}"
BOOT_TIMEOUT="${EMBEDPDF_BOOT_TIMEOUT:-600}"
PROGRAM_SOURCE="$SOURCE_DIR/testing/tools/epdf_run_target.c"
SWIFT_SOURCE="$SOURCE_DIR/testing/tools/epdf_run_target.swift"
XCFRAMEWORK_ZIP="$ARTIFACT_DIR/EmbedPDFRuntime.xcframework.zip"
PDF="$SOURCE_DIR/testing/resources/hello_world.pdf"
EXPECTED_TEXT="Hello, world!"

case "$TARGET" in
  ios-arm64 | ios-sim-arm64 | android-arm64 | android-x64) ;;
  *)
    echo "usage: $0 <ios-arm64|ios-sim-arm64|android-arm64|android-x64> [<archive>]" >&2
    exit 1
    ;;
esac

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

# The program sits next to lib/, as in an app bundle.
PROGRAM="$PACKAGE/epdf_run_target"
CFLAGS=(-std=c11 -O1 -Wall -I "$PACKAGE/include" "$PROGRAM_SOURCE"
  -L "$PACKAGE/lib" -lembedpdf -o "$PROGRAM")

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
  else
    echo "no $(basename "$XCFRAMEWORK_ZIP") in $ARTIFACT_DIR: the archive only"
  fi
  if [[ "$TARGET" == ios-arm64 ]]; then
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

# Builds testing/tools/epdf_run_target.swift ($3) against the target's slice
# of EmbedPDFRuntime.xcframework.zip, for the SDK $1 and the triple $2. The
# framework is copied to Frameworks/ next to the program, as in an app.
build_swift() {
  local sdk="$1" triple="$2" program="$3"
  local unzipped="$WORK/xcframework"
  mkdir -p "$unzipped" "$(dirname "$program")/Frameworks"
  unzip -q "$XCFRAMEWORK_ZIP" -d "$unzipped"
  local xcframework="$unzipped/EmbedPDFRuntime.xcframework"
  local variant=""
  if [[ "$TARGET" == ios-sim-* ]]; then
    variant=simulator
  fi
  local slice
  slice="$(python3 -c '
import plistlib, sys
with open(sys.argv[1], "rb") as f:
  libraries = plistlib.load(f)["AvailableLibraries"]
for library in libraries:
  if (library["SupportedPlatform"] == "ios" and
      library.get("SupportedPlatformVariant", "") == sys.argv[2] and
      "arm64" in library["SupportedArchitectures"]):
    print(library["LibraryIdentifier"])
    break
else:
  sys.exit("no arm64 iOS %s slice in %s" % (sys.argv[2] or "device", sys.argv[1]))
' "$xcframework/Info.plist" "$variant")"
  local framework="$xcframework/$slice/EmbedPDFRuntime.framework"

  # The XCFramework must be of the archive's commit.
  local commit built
  commit="$(plutil -extract EmbedPDFRuntimeCommit raw "$framework/Info.plist")"
  built="$(python3 -c 'import json, sys; print(json.load(open(sys.argv[1]))["sha"])' \
    "$PACKAGE/BUILD-METADATA.json")"
  if [[ "$commit" != "$built" ]]; then
    echo "$(basename "$XCFRAMEWORK_ZIP") is of $commit, the archive of $built" >&2
    return 1
  fi

  cp -R "$framework" "$(dirname "$program")/Frameworks/"
  xcrun --sdk "$sdk" swiftc -target "$triple" -F "$xcframework/$slice" \
    -Xlinker -rpath -Xlinker @executable_path/Frameworks -Xlinker -fatal_warnings \
    -o "$program" "$SWIFT_SOURCE"
  echo "linked $(basename "$program") for $triple against $(basename "$XCFRAMEWORK_ZIP") ($slice)"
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
esac
echo "run-target: $TARGET ok"
