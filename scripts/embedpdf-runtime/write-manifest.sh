#!/usr/bin/env bash
# Copyright 2026 CloudPDF LTD
# SPDX-License-Identifier: Apache-2.0

set -euo pipefail

SOURCE_DIR="${PDF_RUNTIME_SOURCE_DIR:-$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)}"
ARTIFACT_DIR="${PDF_RUNTIME_ARTIFACT_DIR:-$SOURCE_DIR/out/embedpdf-runtime-artifacts}"
RELEASE_BASE_URL="${PDF_RUNTIME_RELEASE_BASE_URL:-}"
# The upstream PDFium commit the release is based on: the --json output of
# check-upstream-freshness.py, which the release gate writes.
UPSTREAM_FILE="${PDF_RUNTIME_UPSTREAM_FILE:-}"
OUT_FILE="${1:-$ARTIFACT_DIR/pdf-runtime-build.generated.json}"
SHA="$(git -C "$SOURCE_DIR" rev-parse HEAD)"

if [[ -z "$RELEASE_BASE_URL" ]]; then
  echo "PDF_RUNTIME_RELEASE_BASE_URL is required" >&2
  exit 1
fi
if [[ -z "$UPSTREAM_FILE" || ! -f "$UPSTREAM_FILE" ]]; then
  echo "PDF_RUNTIME_UPSTREAM_FILE is required (check-upstream-freshness.py --json)" >&2
  exit 1
fi

node - <<'NODE' "$ARTIFACT_DIR" "$RELEASE_BASE_URL" "$OUT_FILE" "$SHA" "$UPSTREAM_FILE"
const fs = require('node:fs');
const path = require('node:path');
const crypto = require('node:crypto');

const [artifactDir, releaseBaseUrl, outFile, sha, upstreamFile] = process.argv.slice(2);
const gate = JSON.parse(fs.readFileSync(upstreamFile, 'utf8'));
const upstream = { sha: gate.sha, date: gate.date };
const artifacts = {};

// A release file's url and SHA-256 (for a Swift Package Manager binary target,
// its checksum).
function releaseFile(file) {
  const full = path.join(artifactDir, file);
  const sha256 = crypto.createHash('sha256').update(fs.readFileSync(full)).digest('hex');
  return {
    url: `${releaseBaseUrl.replace(/\/$/, '')}/${file}`,
    sha256,
  };
}

for (const file of fs.readdirSync(artifactDir)) {
  const match = file.match(/^libembedpdf-runtime-(.+)-[a-f0-9]+\.tar\.gz$/);
  if (!match) continue;
  artifacts[match[1]] = releaseFile(file);
}

// The XCFramework (package-xcframework.sh) has a key of its own: artifacts
// keeps one key per target.
const xcframeworkFile = 'EmbedPDFRuntime.xcframework.zip';
if (!fs.existsSync(path.join(artifactDir, xcframeworkFile))) {
  console.error(`no ${xcframeworkFile} in ${artifactDir}: run package-xcframework.sh`);
  process.exit(1);
}
const xcframework = releaseFile(xcframeworkFile);

fs.writeFileSync(
  outFile,
  JSON.stringify({ fork: 'embedpdf/runtime', sha, upstream, artifacts, xcframework }, null, 2) +
    '\n',
);
NODE

echo "$OUT_FILE"
