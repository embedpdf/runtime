#!/usr/bin/env bash
# Copyright 2026 CloudPDF LTD
# SPDX-License-Identifier: Apache-2.0

# Makes the release's XCFramework from the iOS archives that
# package-target.sh wrote, without building again
# (docs/embedpdf/fork-ledger.md, rule release-contents):
# EmbedPDFRuntime.xcframework.zip, ios-arm64 and ios-sim-arm64 as one
# XCFramework at the zip's root: a Swift Package Manager binary target (url and
# checksum) or a framework to drag in. Needs macOS with Xcode. It is checked
# before it is written. run-target.sh uses it where it uses the archives.
#
# Usage: package-xcframework.sh
#   The archives are read from PDF_RUNTIME_ARTIFACT_DIR (default
#   out/embedpdf-runtime-artifacts) and must be of this checkout's commit; the
#   XCFramework is written there too.

set -euo pipefail

SOURCE_DIR="${PDF_RUNTIME_SOURCE_DIR:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
ARTIFACT_DIR="${PDF_RUNTIME_ARTIFACT_DIR:-$SOURCE_DIR/out/embedpdf-runtime-artifacts}"
STAGING="$SOURCE_DIR/out/embedpdf-runtime-staging/xcframework"
SCRIPTS="$SOURCE_DIR/scripts/embedpdf-runtime"
SHA="$(git -C "$SOURCE_DIR" rev-parse HEAD)"

# The framework's bundle identifier and its version. App Store validation wants
# CFBundleShortVersionString and CFBundleVersion as dot-separated integers, and
# releases are named by commit, so the version is the commit's date in UTC
# (such as 2026.12.8): commits of one day share it, and Info.plist names the
# commit next to it (EmbedPDFRuntimeCommit).
BUNDLE_ID="com.embedpdf.runtime"
VERSION="$(TZ=UTC git -C "$SOURCE_DIR" show -s --date=format-local:%Y.%m.%d --format=%cd HEAD |
  awk -F. '{ printf "%d.%d.%d", $1, $2, $3 }')"

# The privacy manifest. The library tracks nothing and collects
# no data. Of Apple's required-reason APIs it calls fstat, for the size of a
# document the app opens by path, and stat, to tell font files from folders
# when it looks for an installed font; both are in the file timestamp category
# (DECLARED_SYMBOLS below).
write_privacy_manifest() {
  cat >"$1" <<'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>NSPrivacyTracking</key>
	<false/>
	<key>NSPrivacyTrackingDomains</key>
	<array/>
	<key>NSPrivacyCollectedDataTypes</key>
	<array/>
	<key>NSPrivacyAccessedAPITypes</key>
	<array>
		<dict>
			<key>NSPrivacyAccessedAPIType</key>
			<string>NSPrivacyAccessedAPICategoryFileTimestamp</string>
			<key>NSPrivacyAccessedAPITypeReasons</key>
			<array>
				<string>C617.1</string>
				<string>3B52.1</string>
			</array>
		</dict>
	</array>
</dict>
</plist>
EOF
}

# Apple's required-reason APIs
# (developer.apple.com/documentation/bundleresources/app-privacy-configuration/nsprivacyaccessedapitypes/nsprivacyaccessedapitype)
# as the symbols a library imports to reach them. By name: the C functions
# (with the ...64 names libSystem also exports), the CoreFoundation and
# Foundation keys for creation and modification dates and volume capacity
# (kCFURL...Key, NSURL...Key, NSFile...), and NSClassFromString.
REQUIRED_REASON_SYMBOLS="
  fgetattrlist fstat fstat64 fstatat fstatat64 fstatfs fstatfs64 fstatvfs getattrlist
  getattrlistat getattrlistbulk lstat lstat64 mach_absolute_time stat stat64 statfs
  statfs64 statvfs
  kCFURLCreationDateKey kCFURLContentModificationDateKey kCFURLVolumeAvailableCapacityKey
  kCFURLVolumeAvailableCapacityForImportantUsageKey
  kCFURLVolumeAvailableCapacityForOpportunisticUsageKey kCFURLVolumeTotalCapacityKey
  NSURLCreationDateKey NSURLContentModificationDateKey NSURLVolumeAvailableCapacityKey
  NSURLVolumeAvailableCapacityForImportantUsageKey
  NSURLVolumeAvailableCapacityForOpportunisticUsageKey NSURLVolumeTotalCapacityKey
  NSFileCreationDate NSFileModificationDate NSFileSystemFreeSize NSFileSystemSize
  NSClassFromString"
# By prefix: user defaults from C (CFPreferences...), and Objective-C, where the
# rest of the list are methods (NSUserDefaults, systemUptime,
# fileModificationDate, activeInputModes): any class the library imports and
# the runtime, which also finds a class by its name.
REQUIRED_REASON_PREFIXES='CFPreferences OBJC_CLASS_$_ objc_'
# Those the library imports, which the privacy manifest accounts for.
# Packaging stops when it imports another one, until the manifest says why.
DECLARED_SYMBOLS="fstat stat"

if (($# != 0)); then
  echo "usage: $0" >&2
  exit 1
fi

# Unpacks a target's archive into $STAGING/<target>/archive and checks that it
# is of this checkout's commit.
unpack() {
  local target="$1" archives
  shopt -s nullglob
  archives=("$ARTIFACT_DIR/libembedpdf-runtime-$target-"*.tar.gz)
  shopt -u nullglob
  if ((${#archives[@]} != 1)); then
    echo "expected one archive for $target in $ARTIFACT_DIR, found ${#archives[@]}" >&2
    return 1
  fi
  local dir="$STAGING/$target/archive"
  mkdir -p "$dir"
  tar -xzf "${archives[0]}" -C "$dir"
  local built
  built="$(python3 -c 'import json, sys; print(json.load(open(sys.argv[1]))["sha"])' \
    "$dir/BUILD-METADATA.json")"
  if [[ "$built" != "$SHA" ]]; then
    echo "${archives[0]} is of $built, this checkout is $SHA" >&2
    return 1
  fi
  echo "archive: ${archives[0]}"
}

# The required-reason symbols the library imports must be the declared ones.
check_required_reason_apis() {
  local binary="$1" imports symbol prefix uses=""
  local symbols=" $(echo $REQUIRED_REASON_SYMBOLS) "
  imports="$(xcrun nm -u "$binary" | sed 's/^_//' | LC_ALL=C sort)"
  while read -r symbol; do
    if [[ "$symbols" == *" $symbol "* ]]; then
      uses+="${uses:+ }$symbol"
      continue
    fi
    for prefix in $REQUIRED_REASON_PREFIXES; do
      if [[ "$symbol" == "$prefix"* ]]; then
        uses+="${uses:+ }$symbol"
        break
      fi
    done
  done <<<"$imports"
  if [[ "$uses" != "$DECLARED_SYMBOLS" ]]; then
    echo "$binary imports '$uses' of Apple's required-reason APIs; the privacy" \
      "manifest accounts for '$DECLARED_SYMBOLS'" >&2
    return 1
  fi
}

# The framework of one iOS archive: Mach-O platform number (LC_BUILD_VERSION)
# and the name Info.plist gives it.
make_framework() {
  local target="$1" platform_number="$2" platform_name="$3"
  local archive="$STAGING/$target/archive"
  local framework="$STAGING/$target/EmbedPDFRuntime.framework"
  local binary="$framework/EmbedPDFRuntime"
  local floor
  floor="$("$SCRIPTS/archive-arg.sh" "$archive" ios_deployment_target)"

  mkdir -p "$framework/Headers" "$framework/Modules"
  cp "$archive/lib/libembedpdf.dylib" "$binary"
  xcrun install_name_tool -id @rpath/EmbedPDFRuntime.framework/EmbedPDFRuntime "$binary"
  check_required_reason_apis "$binary"

  # The library must be for this platform and need no newer system than the
  # floor Info.plist states.
  local build_version
  build_version="$(xcrun otool -l "$binary" | awk '
    $1 == "cmd" { in_build = ($2 == "LC_BUILD_VERSION") }
    in_build && ($1 == "platform" || $1 == "minos") { printf "%s ", $2 }')"
  if [[ "$build_version" != "$platform_number $floor " ]]; then
    echo "$target: LC_BUILD_VERSION platform, minos is '$build_version'," \
      "expected '$platform_number $floor'" >&2
    return 1
  fi

  # The C headers at the top of include/, in one module. include/cpp/ is C++
  # only and reaches its headers with "../": it stays out.
  cp "$archive"/include/*.h "$framework/Headers/"
  {
    echo "// The EmbedPDF runtime's C API, as one module. Made by"
    echo "// scripts/embedpdf-runtime/package-xcframework.sh."
    echo
    local header
    for header in "$archive"/include/*.h; do
      echo "#include \"$(basename "$header")\""
    done
  } >"$framework/Headers/EmbedPDFRuntime.h"
  cat >"$framework/Modules/module.modulemap" <<'EOF'
framework module EmbedPDFRuntime {
  umbrella header "EmbedPDFRuntime.h"
  export *
  module * { export * }
}
EOF

  cat >"$framework/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>CFBundleDevelopmentRegion</key>
	<string>en</string>
	<key>CFBundleExecutable</key>
	<string>EmbedPDFRuntime</string>
	<key>CFBundleIdentifier</key>
	<string>$BUNDLE_ID</string>
	<key>CFBundleInfoDictionaryVersion</key>
	<string>6.0</string>
	<key>CFBundleName</key>
	<string>EmbedPDFRuntime</string>
	<key>CFBundlePackageType</key>
	<string>FMWK</string>
	<key>CFBundleShortVersionString</key>
	<string>$VERSION</string>
	<key>CFBundleVersion</key>
	<string>$VERSION</string>
	<key>CFBundleSupportedPlatforms</key>
	<array>
		<string>$platform_name</string>
	</array>
	<key>MinimumOSVersion</key>
	<string>$floor</string>
	<key>EmbedPDFRuntimeCommit</key>
	<string>$SHA</string>
</dict>
</plist>
EOF
  plutil -lint "$framework/Info.plist" >/dev/null
  write_privacy_manifest "$framework/PrivacyInfo.xcprivacy"
  plutil -lint "$framework/PrivacyInfo.xcprivacy" >/dev/null

  # A new install name breaks the linker's ad hoc signature. The simulator
  # needs one to load the library: sign the framework again, ad hoc. The
  # device slice stays unsigned: the app signs what it embeds.
  if [[ "$platform_name" == iPhoneSimulator ]]; then
    codesign --force --sign - "$framework"
    codesign --verify --strict "$framework"
    echo "$target: signed ad hoc"
  else
    if codesign --display "$binary" >/dev/null 2>&1; then
      codesign --remove-signature "$binary"
    fi
    echo "$target: unsigned"
  fi
  echo "$target: EmbedPDFRuntime.framework, iOS $floor, $VERSION"
}

# Checks that each slice imports as one module: from Objective-C with
# modules, from C and C++ through the umbrella header, and from Swift.
# run-target.sh links and runs the Swift program.
check_module() {
  local xcframework="$1" slice
  local cache="$STAGING/module-cache"
  for slice in "$xcframework"/*/EmbedPDFRuntime.framework; do
    local dir="${slice%/EmbedPDFRuntime.framework}"
    local floor sdk triple
    floor="$(plutil -extract MinimumOSVersion raw "$slice/Info.plist")"
    if [[ "$(plutil -extract CFBundleSupportedPlatforms.0 raw "$slice/Info.plist")" == iPhoneSimulator ]]; then
      sdk=iphonesimulator
      triple="arm64-apple-ios$floor-simulator"
    else
      sdk=iphoneos
      triple="arm64-apple-ios$floor"
    fi
    echo '@import EmbedPDFRuntime;' |
      xcrun --sdk "$sdk" clang -target "$triple" -fmodules -fmodules-cache-path="$cache" \
        -F "$dir" -Wincomplete-umbrella -Werror -fsyntax-only -x objective-c -
    local language
    for language in c c++; do
      echo '#include <EmbedPDFRuntime/EmbedPDFRuntime.h>' |
        xcrun --sdk "$sdk" clang -target "$triple" -F "$dir" -Wall -Wextra -Werror \
          -fsyntax-only -x "$language" -
    done
    xcrun --sdk "$sdk" swiftc -typecheck -target "$triple" -F "$dir" \
      -module-cache-path "$cache" "$SOURCE_DIR/testing/tools/epdf_run_target.swift"
    echo "$(basename "$dir"): imports as one module for $triple (Objective-C, C, C++, Swift)"
  done
}

package_xcframework() {
  local package="EmbedPDFRuntime.xcframework.zip"
  unpack ios-arm64
  unpack ios-sim-arm64
  make_framework ios-arm64 2 iPhoneOS
  make_framework ios-sim-arm64 7 iPhoneSimulator

  local xcframework="$STAGING/EmbedPDFRuntime.xcframework"
  xcodebuild -create-xcframework \
    -framework "$STAGING/ios-arm64/EmbedPDFRuntime.framework" \
    -framework "$STAGING/ios-sim-arm64/EmbedPDFRuntime.framework" \
    -output "$xcframework" >/dev/null
  check_module "$xcframework"

  # Swift Package Manager wants the XCFramework at the zip's root; its
  # checksum is the zip's SHA-256.
  rm -f "$ARTIFACT_DIR/$package"
  (cd "$STAGING" && zip -q -r -y -X "$ARTIFACT_DIR/$package" EmbedPDFRuntime.xcframework)
  echo "$ARTIFACT_DIR/$package sha256 $(shasum -a 256 "$ARTIFACT_DIR/$package" | cut -d' ' -f1)"
}

rm -rf "$STAGING"
mkdir -p "$STAGING" "$ARTIFACT_DIR"
package_xcframework
