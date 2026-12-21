#!/usr/bin/env python3
# Copyright 2026 CloudPDF LTD
# SPDX-License-Identifier: Apache-2.0
"""Check that a runtime library exports exactly the C API its headers declare.

The C API is every function public/*.h declares with FPDF_EXPORT, as the
library's build sees it: the headers go through the preprocessor with the
defines the build compiled fpdfsdk with (obj/fpdfsdk/fpdfsdk.ninja), so a
function behind an option the library was built without (XFA, V8, Skia) isn't
expected. The library's exports are its dynamic symbols (ELF) or its external
symbols (Mach-O, without the leading underscore).

A name in one set and not the other fails: an export the headers don't declare
(FreeType, the C++ library, the unwinder, a compiler helper) and a declared
function the library doesn't export.

Usage:
  check-exports.py <library> [--out-dir DIR] [--list]

  --out-dir  the build folder. Default: the nearest folder above the library
             that holds build.ninja (Android's lib.unstripped/ included).
  --list     print the exported C API, one name per line, and nothing else.
"""

import argparse
import glob
import os
import re
import shlex
import subprocess
import sys
import tempfile

SOURCE_DIR = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
LLVM_BIN = os.path.join(SOURCE_DIR, 'third_party', 'llvm-build', 'Release+Asserts',
                        'bin')
# FPDF_EXPORT outside Windows (public/fpdfview.h), then the return type, then
# the name.
DECLARATION = re.compile(r'__attribute__\(\(visibility\("default"\)\)\)[^;{(]*?\b(\w+)\s*\(')
SYSTEM_INCLUDE = re.compile(r'^\s*#\s*include\s*<([^>]+)>', re.MULTILINE)


def find_out_dir(library):
  folder = os.path.dirname(os.path.abspath(library))
  while True:
    if os.path.exists(os.path.join(folder, 'build.ninja')):
      return folder
    parent = os.path.dirname(folder)
    if parent == folder:
      sys.exit(f'no build.ninja above {library}; pass --out-dir')
    folder = parent


def build_defines(out_dir):
  """The -D flags fpdfsdk was compiled with, from its ninja file."""
  ninja = os.path.join(out_dir, 'obj', 'fpdfsdk', 'fpdfsdk.ninja')
  with open(ninja, encoding='utf-8') as f:
    for line in f:
      if line.startswith('defines = '):
        value = line[len('defines = '):].rstrip('\n')
        value = re.sub(r'\$(.)', r'\1', value)  # ninja escapes: $ , $:, $$
        return [arg for arg in shlex.split(value) if arg.startswith('-D')]
  sys.exit(f'{ninja} has no defines line')


def declared_api(out_dir):
  headers = sorted(glob.glob(os.path.join(SOURCE_DIR, 'public', '*.h')))
  defines = build_defines(out_dir)
  if '-DFPDF_IMPLEMENTATION' not in defines:
    defines.append('-DFPDF_IMPLEMENTATION')
  with tempfile.TemporaryDirectory() as stubs:
    # Only the declarations matter, so the system headers the public headers
    # include are empty: no sysroot needed on any host.
    for header in headers:
      with open(header, encoding='utf-8') as f:
        for name in SYSTEM_INCLUDE.findall(f.read()):
          stub = os.path.join(stubs, name)
          os.makedirs(os.path.dirname(stub), exist_ok=True)
          open(stub, 'w').close()
    source = ''.join(f'#include "public/{os.path.basename(h)}"\n' for h in headers)
    result = subprocess.run([
        os.path.join(LLVM_BIN, 'clang'), '-x', 'c', '-E', '-P', '-nostdinc',
        '-isystem', stubs, '-I', SOURCE_DIR, *defines, '-'
    ],
                            input=source,
                            capture_output=True,
                            text=True,
                            check=False)
  if result.returncode != 0:
    sys.exit(f'preprocessing public/*.h failed:\n{result.stderr}')
  return set(DECLARATION.findall(result.stdout))


def library_exports(library):
  with open(library, 'rb') as f:
    magic = f.read(4)
  nm = os.path.join(LLVM_BIN, 'llvm-nm')
  if magic == b'\x7fELF':
    command = [nm, '--dynamic', '--defined-only', '--format=just-symbols', library]
    strip = ''
  elif magic in (b'\xcf\xfa\xed\xfe', b'\xce\xfa\xed\xfe'):
    command = [
        nm, '--extern-only', '--defined-only', '--format=just-symbols', library
    ]
    strip = '_'
  else:
    sys.exit(f'{library}: not an ELF or Mach-O library')
  names = subprocess.run(command, capture_output=True, text=True,
                         check=True).stdout.split()
  if not names:
    sys.exit(f'{library}: no exported symbols')
  return {n[len(strip):] if strip and n.startswith(strip) else n for n in names}


def main():
  parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
  parser.add_argument('library')
  parser.add_argument('--out-dir')
  parser.add_argument('--list', action='store_true')
  args = parser.parse_args()

  out_dir = args.out_dir or find_out_dir(args.library)
  declared = declared_api(out_dir)
  if args.list:
    print('\n'.join(sorted(declared)))
    return 0
  exported = library_exports(args.library)

  extra = sorted(exported - declared)
  missing = sorted(declared - exported)
  print(f'{args.library}: {len(exported)} exported, {len(declared)} declared '
        f'in public/*.h, {len(exported & declared)} in both')
  for name in extra:
    print(f'  exported, not declared: {name}')
  for name in missing:
    print(f'  declared, not exported: {name}')
  if extra or missing:
    print(f'exports: {len(extra)} extra, {len(missing)} missing')
    return 1
  print('exports: ok')
  return 0


if __name__ == '__main__':
  sys.exit(main())
