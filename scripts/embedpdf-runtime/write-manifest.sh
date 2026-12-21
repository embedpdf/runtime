#!/usr/bin/env bash
# Copyright 2026 CloudPDF LTD
# SPDX-License-Identifier: Apache-2.0

# Writes the release manifest: the fork's commit, the upstream PDFium commit it
# is based on, and the url and SHA-256 of every archive and of the XCFramework
# (docs/embedpdf/fork-ledger.md, rule release-contents). Every file it lists
# must be of this checkout's commit, as the file says (release-file-commit.py),
# and each target must have one archive; otherwise it names each file that
# isn't and writes nothing.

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

node - <<'NODE' "$ARTIFACT_DIR" "$RELEASE_BASE_URL" "$OUT_FILE" "$SHA" "$UPSTREAM_FILE" \
  "$SOURCE_DIR/scripts/embedpdf-runtime/release-file-commit.py"
const fs = require('node:fs');
const path = require('node:path');
const crypto = require('node:crypto');
const { execFileSync } = require('node:child_process');

const [artifactDir, releaseBaseUrl, outFile, sha, upstreamFile, commitReader] =
  process.argv.slice(2);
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

// Every file the manifest lists is of its commit: a run whose jobs built
// different commits must not publish them under one name.
const refused = [];
function checkCommit(file) {
  let commit;
  try {
    commit = execFileSync('python3', [commitReader, path.join(artifactDir, file)], {
      encoding: 'utf8',
      stdio: ['ignore', 'pipe', 'pipe'],
    }).trim();
  } catch (error) {
    refused.push((error.stderr || error.message).trim());
    return;
  }
  if (commit !== sha) refused.push(`${file} is of ${commit}, the manifest of ${sha}`);
}

const archiveOf = {};
for (const file of fs.readdirSync(artifactDir).sort()) {
  const match = file.match(/^libembedpdf-runtime-(.+)-[a-f0-9]+\.tar\.gz$/);
  if (!match) continue;
  const target = match[1];
  if (archiveOf[target]) {
    refused.push(`two archives of ${target}: ${archiveOf[target]} and ${file}`);
    continue;
  }
  archiveOf[target] = file;
  checkCommit(file);
  artifacts[target] = releaseFile(file);
}

// The XCFramework (package-xcframework.sh) has a key of its own: artifacts
// keeps one key per target.
const xcframeworkFile = 'EmbedPDFRuntime.xcframework.zip';
if (!fs.existsSync(path.join(artifactDir, xcframeworkFile))) {
  console.error(`no ${xcframeworkFile} in ${artifactDir}: run package-xcframework.sh`);
  process.exit(1);
}
checkCommit(xcframeworkFile);
const xcframework = releaseFile(xcframeworkFile);

if (refused.length) {
  for (const line of refused) console.error(line);
  console.error(`no manifest written: ${refused.length} file(s) refused`);
  process.exit(1);
}

fs.writeFileSync(
  outFile,
  JSON.stringify({ fork: 'embedpdf/runtime', sha, upstream, artifacts, xcframework }, null, 2) +
    '\n',
);
NODE

echo "$OUT_FILE"
