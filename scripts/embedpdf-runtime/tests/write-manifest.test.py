#!/usr/bin/env python3
# Copyright 2026 CloudPDF LTD
# SPDX-License-Identifier: Apache-2.0

"""Checks that write-manifest.sh lists only files of its commit.

Each case writes a folder of release files as the jobs make them (archives with
BUILD-METADATA.json, an XCFramework zip whose frameworks name their commit in
Info.plist, the macOS one in the versioned layout with its links), of this
checkout's commit unless the case says otherwise, and runs write-manifest.sh
on it. Files of one commit give a manifest of every file; an archive or an
XCFramework of another commit, two archives of one target, an XCFramework
whose frameworks name two commits, or an archive that cannot be read give
none, and a message that names each file. Needs Python 3 and Node; reads no
network.

Usage: scripts/embedpdf-runtime/tests/write-manifest.test.py
"""

import hashlib
import io
import json
import os
import plistlib
import shutil
import subprocess
import sys
import tarfile
import tempfile
import zipfile

TESTS_DIR = os.path.dirname(os.path.abspath(__file__))
SOURCE_DIR = os.path.abspath(os.path.join(TESTS_DIR, '..', '..', '..'))
SCRIPT = os.path.join(SOURCE_DIR, 'scripts', 'embedpdf-runtime', 'write-manifest.sh')
HEAD = subprocess.run(['git', '-C', SOURCE_DIR, 'rev-parse', 'HEAD'], check=True,
                      capture_output=True, text=True).stdout.strip()
OTHER = '0123456789abcdef0123456789abcdef01234567'
TARGETS = ['android-arm64', 'ios-arm64', 'linux-x64']
BASE_URL = 'https://github.com/embedpdf/runtime/releases/download/runtime-test'
XCFRAMEWORK = 'EmbedPDFRuntime.xcframework.zip'

failures = 0


def fail(message):
  global failures
  print(f'FAIL: {message}', file=sys.stderr)
  failures += 1


def archive_name(target, commit, digits=9):
  return f'libembedpdf-runtime-{target}-{commit[:digits]}.tar.gz'


def write_archive(folder, target, commit, digits=9):
  name = archive_name(target, commit, digits)
  with tarfile.open(os.path.join(folder, name), 'w:gz') as archive:
    for member, data in (
        ('./BUILD-METADATA.json',
         json.dumps({'name': 'embedpdf-runtime', 'target': target, 'sha': commit,
                     'createdAt': '2026-12-10T00:00:00Z'}).encode()),
        ('./lib/libembedpdf.so', b'library ' + target.encode()),
    ):
      info = tarfile.TarInfo(member)
      info.size = len(data)
      archive.addfile(info, io.BytesIO(data))
  return name


def write_xcframework(folder, commits):
  """commits: the commit each of the three frameworks' Info.plist names."""
  root = 'EmbedPDFRuntime.xcframework'
  with zipfile.ZipFile(os.path.join(folder, XCFRAMEWORK), 'w') as zip_file:
    zip_file.writestr(f'{root}/Info.plist',
                      plistlib.dumps({'AvailableLibraries': [], 'XCFrameworkFormatVersion': '1.0'}))
    slices = [
        ('ios-arm64', 'Info.plist'),
        ('ios-arm64-simulator', 'Info.plist'),
        ('macos-arm64_x86_64', 'Versions/A/Resources/Info.plist'),
    ]
    for (slice_name, plist), commit in zip(slices, commits):
      framework = f'{root}/{slice_name}/EmbedPDFRuntime.framework'
      zip_file.writestr(f'{framework}/{plist}',
                        plistlib.dumps({'CFBundleExecutable': 'EmbedPDFRuntime',
                                        'EmbedPDFRuntimeCommit': commit}))
    # The macOS framework's links, kept as links (zip -y).
    framework = f'{root}/macos-arm64_x86_64/EmbedPDFRuntime.framework'
    for link, target in (('Versions/Current', 'A'),
                         ('Resources', 'Versions/Current/Resources')):
      info = zipfile.ZipInfo(f'{framework}/{link}')
      info.external_attr = 0o120755 << 16
      zip_file.writestr(info, target)


def run(folder):
  upstream = os.path.join(folder, 'upstream.json')
  with open(upstream, 'w') as f:
    json.dump({'sha': 'a' * 40, 'date': '2026-12-08T00:00:00Z'}, f)
  out = os.path.join(folder, 'manifest.json')
  env = dict(os.environ, PDF_RUNTIME_ARTIFACT_DIR=os.path.join(folder, 'files'),
             PDF_RUNTIME_RELEASE_BASE_URL=BASE_URL, PDF_RUNTIME_UPSTREAM_FILE=upstream)
  env.pop('PDF_RUNTIME_SOURCE_DIR', None)
  done = subprocess.run(['bash', SCRIPT, out], env=env, capture_output=True, text=True)
  return done, out


def case(name, make, check):
  folder = tempfile.mkdtemp(prefix='write-manifest-test.')
  try:
    files = os.path.join(folder, 'files')
    os.mkdir(files)
    make(files)
    done, out = run(folder)
    check(name, done, out, files)
  finally:
    shutil.rmtree(folder)


def refused(*lines):
  def check(name, done, out, files):
    if done.returncode != 1:
      fail(f'{name}: exit {done.returncode}, want 1; {done.stderr!r}')
    if os.path.exists(out):
      fail(f'{name}: wrote a manifest')
    for line in lines:
      if line not in done.stderr.splitlines():
        fail(f'{name}: no line {line!r} in {done.stderr!r}')
  return check


def one_commit(files):
  for target in TARGETS:
    write_archive(files, target, HEAD)
  write_xcframework(files, [HEAD] * 3)


def manifest_lists_every_file(name, done, out, files):
  if done.returncode != 0:
    fail(f'{name}: exit {done.returncode}; {done.stderr!r}')
    return
  with open(out) as f:
    manifest = json.load(f)

  def entry(file):
    with open(os.path.join(files, file), 'rb') as f:
      return {'url': f'{BASE_URL}/{file}', 'sha256': hashlib.sha256(f.read()).hexdigest()}

  want = {
      'fork': 'embedpdf/runtime',
      'sha': HEAD,
      'upstream': {'sha': 'a' * 40, 'date': '2026-12-08T00:00:00Z'},
      'artifacts': {t: entry(archive_name(t, HEAD)) for t in TARGETS},
      'xcframework': entry(XCFRAMEWORK),
  }
  if manifest != want:
    fail(f'{name}: manifest {json.dumps(manifest)}, want {json.dumps(want)}')


def foreign_archive(files):
  one_commit(files)
  os.remove(os.path.join(files, archive_name('linux-x64', HEAD)))
  write_archive(files, 'linux-x64', OTHER)


def two_archives(files):
  one_commit(files)
  write_archive(files, 'ios-arm64', HEAD, digits=10)


def foreign_xcframework(files):
  for target in TARGETS:
    write_archive(files, target, HEAD)
  write_xcframework(files, [OTHER] * 3)


def mixed_xcframework(files):
  for target in TARGETS:
    write_archive(files, target, HEAD)
  write_xcframework(files, [HEAD, HEAD, OTHER])


def unreadable_archive(files):
  one_commit(files)
  with open(os.path.join(files, archive_name('linux-x64', HEAD)), 'w') as f:
    f.write('not an archive\n')


def refused_by_path(name, done, out, files):
  refused('no manifest written: 1 file(s) refused')(name, done, out, files)
  path = os.path.join(files, archive_name('linux-x64', HEAD))
  if not any(line.startswith(f'{path}: cannot be read') for line in done.stderr.splitlines()):
    fail(f'{name}: no line names {path} in {done.stderr!r}')


case('files of one commit', one_commit, manifest_lists_every_file)
case('an archive of another commit', foreign_archive,
     refused(f'{archive_name("linux-x64", OTHER)} is of {OTHER}, the manifest of {HEAD}',
             'no manifest written: 1 file(s) refused'))
case('two archives of one target', two_archives,
     refused(f'two archives of ios-arm64: {archive_name("ios-arm64", HEAD)} and '
             f'{archive_name("ios-arm64", HEAD, 10)}',
             'no manifest written: 1 file(s) refused'))
case('an XCFramework of another commit', foreign_xcframework,
     refused(f'{XCFRAMEWORK} is of {OTHER}, the manifest of {HEAD}',
             'no manifest written: 1 file(s) refused'))
case('an XCFramework whose frameworks name two commits', mixed_xcframework,
     refused('no manifest written: 1 file(s) refused'))
case('an archive that cannot be read', unreadable_archive, refused_by_path)

if failures:
  print(f'{failures} failure(s)', file=sys.stderr)
  sys.exit(1)
print('write-manifest.sh lists only files of its commit: 6 cases')
