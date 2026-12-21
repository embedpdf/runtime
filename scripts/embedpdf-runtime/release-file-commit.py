#!/usr/bin/env python3
# Copyright 2026 CloudPDF LTD
# SPDX-License-Identifier: Apache-2.0

"""Prints the commit a release file was built from, as the file itself says.

The one reader for every script that checks it (package-xcframework.sh,
run-target.sh, write-manifest.sh):
- an archive of package-target.sh (libembedpdf-runtime-<target>-<hex>.tar.gz):
  the sha of its BUILD-METADATA.json;
- the XCFramework zip of package-xcframework.sh: the EmbedPDFRuntimeCommit of
  each framework's Info.plist, which must all be one.
It fails, naming the file and why, for a file that cannot be read or that
names no commit or more than one.

Usage: release-file-commit.py <file>
"""

import json
import os
import plistlib
import re
import stat
import sys
import tarfile
import zipfile

COMMIT = re.compile(r'[0-9a-f]{40}|[0-9a-f]{64}')
XCFRAMEWORK_ZIP = 'EmbedPDFRuntime.xcframework.zip'


def commit_of(path, value, where):
  if not isinstance(value, str) or not COMMIT.fullmatch(value):
    sys.exit(f'{path}: {where} names no commit ({value!r})')
  return value


def archive_commit(path):
  with tarfile.open(path, 'r:gz') as archive:
    for member in archive.getmembers():
      if member.isfile() and os.path.normpath(member.name) == 'BUILD-METADATA.json':
        metadata = json.load(archive.extractfile(member))
        return commit_of(path, metadata.get('sha'), 'BUILD-METADATA.json')
  sys.exit(f'{path}: no BUILD-METADATA.json')


def xcframework_commit(path):
  commits = set()
  with zipfile.ZipFile(path) as zip_file:
    for info in zip_file.infolist():
      # The macOS framework's links (Resources, Versions/Current) are entries
      # of their own; the Info.plist they lead to is read once, where it is.
      if info.is_dir() or stat.S_ISLNK(info.external_attr >> 16):
        continue
      parts = info.filename.split('/')
      if parts[-1] != 'Info.plist' or 'EmbedPDFRuntime.framework' not in parts:
        continue
      plist = plistlib.loads(zip_file.read(info))
      commits.add(
          commit_of(path, plist.get('EmbedPDFRuntimeCommit'),
                    f'{info.filename} (EmbedPDFRuntimeCommit)'))
  if len(commits) != 1:
    sys.exit(f'{path}: its frameworks name {len(commits)} commits '
             f'({", ".join(sorted(commits)) or "none"}), not one')
  return commits.pop()


def main():
  if len(sys.argv) != 2:
    sys.exit(__doc__.strip().splitlines()[-1])
  path = sys.argv[1]
  name = os.path.basename(path)
  try:
    if name.endswith('.tar.gz'):
      print(archive_commit(path))
    elif name == XCFRAMEWORK_ZIP:
      print(xcframework_commit(path))
    else:
      sys.exit(f'{path}: not a runtime archive (.tar.gz) or {XCFRAMEWORK_ZIP}')
  except Exception as error:  # Whatever stops the read, the message names the file.
    sys.exit(f'{path}: cannot be read ({type(error).__name__}: {error})')


if __name__ == '__main__':
  main()
