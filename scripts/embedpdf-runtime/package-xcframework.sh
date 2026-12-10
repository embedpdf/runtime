#!/usr/bin/env bash
# Copyright 2026 CloudPDF LTD
# SPDX-License-Identifier: Apache-2.0

# Makes the release's XCFramework from the Apple archives that
# package-target.sh wrote, without building again
# (docs/embedpdf/fork-ledger.md, rule release-contents):
# EmbedPDFRuntime.xcframework.zip, one XCFramework at the zip's root with a
# slice for iOS devices (ios-arm64), one for the iOS simulator (ios-sim-arm64)
# and one for macOS (darwin-arm64 and darwin-x64 joined into one universal
# library): a Swift Package Manager binary target (url and checksum) or a
# framework to drag in. Needs macOS with Xcode. It is checked before it is
# written. run-target.sh uses it where it uses the archives.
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

# The privacy manifest, the same in every slice. The library tracks nothing
# and collects no data. Of Apple's required-reason APIs it calls fstat, for the
# size of a document the app opens by path. It also imports stat: ICU's data
# loader (uprv_mapFile) sizes an ICU data file with it, and nothing in the
# library reaches the loader, as ICU's data is built in for what it asks. Both
# are in the file timestamp category (DECLARED_SYMBOLS below). The font folder
# scan calls neither (the ledger's required-reason-apis). Apple asks for the
# reasons in apps for iOS, iPadOS, tvOS, visionOS and watchOS, not macOS; the
# macOS library is the same in this, and its slice says so too.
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
# A name is compared without the suffix of a libSystem variant (x86_64 macOS
# imports fstat as fstat$INODE64), a prefix with the whole symbol.
check_required_reason_apis() {
  local binary="$1" imports symbol prefix uses=""
  local symbols=" $(echo $REQUIRED_REASON_SYMBOLS) "
  imports="$(xcrun nm -u "$binary" | sed 's/^_//')"
  while read -r symbol; do
    if [[ "$symbols" == *" ${symbol%%\$*} "* ]]; then
      uses+="${symbol%%\$*}"$'\n'
      continue
    fi
    for prefix in $REQUIRED_REASON_PREFIXES; do
      if [[ "$symbol" == "$prefix"* ]]; then
        uses+="$symbol"$'\n'
        break
      fi
    done
  done <<<"$imports"
  uses="$(printf '%s' "$uses" | LC_ALL=C sort -u | paste -sd' ' -)"
  if [[ "$uses" != "$DECLARED_SYMBOLS" ]]; then
    echo "$binary imports '$uses' of Apple's required-reason APIs; the privacy" \
      "manifest accounts for '$DECLARED_SYMBOLS'" >&2
    return 1
  fi
}

# The library must be for the platform with Mach-O number $2 (LC_BUILD_VERSION)
# and need no newer system than the floor $3, which Info.plist states.
check_build_version() {
  local binary="$1" platform_number="$2" floor="$3" build_version
  build_version="$(xcrun otool -l "$binary" | awk '
    $1 == "cmd" { in_build = ($2 == "LC_BUILD_VERSION") }
    in_build && ($1 == "platform" || $1 == "minos") { printf "%s ", $2 }')"
  if [[ "$build_version" != "$platform_number $floor " ]]; then
    echo "$binary: LC_BUILD_VERSION platform, minos is '$build_version'," \
      "expected '$platform_number $floor'" >&2
    return 1
  fi
}

# Headers/ and Modules/ of a framework in $2, from the archive in $1: the C
# headers at the top of include/, in one module. include/cpp/ is C++ only and
# reaches its headers with "../": it stays out.
write_module() {
  local archive="$1" dir="$2"
  mkdir -p "$dir/Headers" "$dir/Modules"
  cp "$archive"/include/*.h "$dir/Headers/"
  {
    echo "// The EmbedPDF runtime's C API, as one module. Made by"
    echo "// scripts/embedpdf-runtime/package-xcframework.sh."
    echo
    local header
    for header in "$archive"/include/*.h; do
      echo "#include \"$(basename "$header")\""
    done
  } >"$dir/Headers/EmbedPDFRuntime.h"
  cat >"$dir/Modules/module.modulemap" <<'EOF'
framework module EmbedPDFRuntime {
  umbrella header "EmbedPDFRuntime.h"
  export *
  module * { export * }
}
EOF
}

# A framework's Info.plist ($1): its platform's name ($2), and its floor ($4)
# under the key the platform reads ($3: MinimumOSVersion on iOS,
# LSMinimumSystemVersion on macOS).
write_info_plist() {
  local file="$1" platform_name="$2" floor_key="$3" floor="$4"
  cat >"$file" <<EOF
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
	<key>$floor_key</key>
	<string>$floor</string>
	<key>EmbedPDFRuntimeCommit</key>
	<string>$SHA</string>
</dict>
</plist>
EOF
  plutil -lint "$file" >/dev/null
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

  mkdir -p "$framework"
  cp "$archive/lib/libembedpdf.dylib" "$binary"
  xcrun install_name_tool -id @rpath/EmbedPDFRuntime.framework/EmbedPDFRuntime "$binary"
  check_required_reason_apis "$binary"
  check_build_version "$binary" "$platform_number" "$floor"
  write_module "$archive" "$framework"
  write_info_plist "$framework/Info.plist" "$platform_name" MinimumOSVersion "$floor"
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

# The macOS framework: darwin-arm64 and darwin-x64 joined into one universal
# library, in the versioned layout of a macOS framework (Versions/A, with
# Versions/Current and the names at the top as symbolic links, which the zip
# keeps). Both archives must be of the same floor and carry the same headers.
make_macos_framework() {
  local framework="$STAGING/macos/EmbedPDFRuntime.framework"
  local version_dir="$framework/Versions/A"
  local binary="$version_dir/EmbedPDFRuntime"
  local target floor="" libraries=()
  for target in darwin-arm64 darwin-x64; do
    local archive="$STAGING/$target/archive" arch target_floor
    case "$target" in
      darwin-arm64) arch=arm64 ;;
      darwin-x64) arch=x86_64 ;;
    esac
    target_floor="$("$SCRIPTS/archive-arg.sh" "$archive" mac_deployment_target)"
    if [[ -n "$floor" && "$target_floor" != "$floor" ]]; then
      echo "$target is built for macOS $target_floor, darwin-arm64 for $floor" >&2
      return 1
    fi
    floor="$target_floor"
    local library="$archive/lib/libembedpdf.dylib"
    if [[ "$(xcrun lipo -archs "$library")" != "$arch" ]]; then
      echo "$library is for $(xcrun lipo -archs "$library"), not $arch" >&2
      return 1
    fi
    check_build_version "$library" 1 "$floor"
    check_required_reason_apis "$library"
    libraries+=("$library")
  done
  diff -r "$STAGING/darwin-arm64/archive/include" "$STAGING/darwin-x64/archive/include"

  mkdir -p "$version_dir/Resources"
  xcrun lipo -create "${libraries[@]}" -output "$binary"
  xcrun install_name_tool -id @rpath/EmbedPDFRuntime.framework/Versions/A/EmbedPDFRuntime "$binary"
  write_module "$STAGING/darwin-arm64/archive" "$version_dir"
  write_info_plist "$version_dir/Resources/Info.plist" MacOSX LSMinimumSystemVersion "$floor"
  write_privacy_manifest "$version_dir/Resources/PrivacyInfo.xcprivacy"
  plutil -lint "$version_dir/Resources/PrivacyInfo.xcprivacy" >/dev/null
  ln -s A "$framework/Versions/Current"
  local name
  for name in EmbedPDFRuntime Headers Modules Resources; do
    ln -s "Versions/Current/$name" "$framework/$name"
  done

  # A new install name breaks the linker's ad hoc signature, and a Mac with
  # Apple silicon loads no unsigned code: sign the framework again, ad hoc.
  # The app signs it again when it embeds it.
  codesign --force --sign - "$framework"
  codesign --verify --strict "$framework"
  echo "macos: EmbedPDFRuntime.framework ($(xcrun lipo -archs "$binary")), macOS $floor," \
    "signed ad hoc, $VERSION"
}

# Checks that each slice imports as one module: from Objective-C with
# modules, from C and C++ through the umbrella header, and from Swift, for
# each of its architectures. run-target.sh links and runs the Swift program.
check_module() {
  local xcframework="$1" slice
  local cache="$STAGING/module-cache"
  for slice in "$xcframework"/*/EmbedPDFRuntime.framework; do
    local dir="${slice%/EmbedPDFRuntime.framework}"
    local info="$slice/Info.plist" floor sdk triples=()
    if [[ -f "$slice/Resources/Info.plist" ]]; then
      info="$slice/Resources/Info.plist"
    fi
    case "$(plutil -extract CFBundleSupportedPlatforms.0 raw "$info")" in
      iPhoneOS)
        floor="$(plutil -extract MinimumOSVersion raw "$info")"
        sdk=iphoneos triples=("arm64-apple-ios$floor")
        ;;
      iPhoneSimulator)
        floor="$(plutil -extract MinimumOSVersion raw "$info")"
        sdk=iphonesimulator triples=("arm64-apple-ios$floor-simulator")
        ;;
      MacOSX)
        floor="$(plutil -extract LSMinimumSystemVersion raw "$info")"
        sdk=macosx triples=("arm64-apple-macos$floor" "x86_64-apple-macos$floor")
        ;;
    esac
    local triple
    for triple in "${triples[@]}"; do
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
  done
}

package_xcframework() {
  local package="EmbedPDFRuntime.xcframework.zip"
  local target
  for target in ios-arm64 ios-sim-arm64 darwin-arm64 darwin-x64; do
    unpack "$target"
  done
  make_framework ios-arm64 2 iPhoneOS
  make_framework ios-sim-arm64 7 iPhoneSimulator
  make_macos_framework

  local xcframework="$STAGING/EmbedPDFRuntime.xcframework"
  xcodebuild -create-xcframework \
    -framework "$STAGING/ios-arm64/EmbedPDFRuntime.framework" \
    -framework "$STAGING/ios-sim-arm64/EmbedPDFRuntime.framework" \
    -framework "$STAGING/macos/EmbedPDFRuntime.framework" \
    -output "$xcframework" >/dev/null
  check_module "$xcframework"

  # Swift Package Manager wants the XCFramework at the zip's root; its
  # checksum is the zip's SHA-256. -y keeps the macOS framework's symbolic
  # links.
  rm -f "$ARTIFACT_DIR/$package"
  (cd "$STAGING" && zip -q -r -y -X "$ARTIFACT_DIR/$package" EmbedPDFRuntime.xcframework)
  echo "$ARTIFACT_DIR/$package sha256 $(shasum -a 256 "$ARTIFACT_DIR/$package" | cut -d' ' -f1)"
}

rm -rf "$STAGING"
mkdir -p "$STAGING" "$ARTIFACT_DIR"
package_xcframework
