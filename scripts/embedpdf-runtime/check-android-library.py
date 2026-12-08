#!/usr/bin/env python3
# Copyright 2026 CloudPDF LTD
# SPDX-License-Identifier: Apache-2.0
"""Check that an Android library is one every Android package can ship as is.

package-target.sh runs it on the library that goes into an Android archive,
before the archive is written (docs/embedpdf/fork-ledger.md, rule
mobile-targets):

- its ABI, from the ELF header: 64-bit, little-endian, a shared object, and
  the target's machine (EM_AARCH64 for android-arm64, EM_X86_64 for
  android-x64);
- every LOAD segment aligned to 16 KB, so it loads on devices with 16 KB
  memory pages;
- no JNI function exported (Java_*, JNI_OnLoad, JNI_OnUnload): the library is
  a C API, and an app's own JNI code calls it;
- the shared libraries it needs: only libc, libm, libdl and liblog, so no
  C++ library or other .so has to ship next to it.

It reads the file itself, so it needs no tools: the same on any host.

Usage:
  check-android-library.py <target> <library>
"""

import struct
import sys

MACHINES = {'android-arm64': (183, 'EM_AARCH64'), 'android-x64': (62, 'EM_X86_64')}
PAGE = 16 * 1024
SYSTEM_LIBRARIES = {'libc.so', 'libm.so', 'libdl.so', 'liblog.so'}
PT_LOAD = 1
SHT_DYNAMIC = 6
SHT_DYNSYM = 11
DT_NEEDED = 1
SHN_UNDEF = 0


def fail(message):
  print(message, file=sys.stderr)
  sys.exit(1)


def string_at(data, offset):
  end = data.index(b'\0', offset)
  return data[offset:end].decode('ascii', 'replace')


def main():
  if len(sys.argv) != 3 or sys.argv[1] not in MACHINES:
    fail(f'usage: {sys.argv[0]} <{"|".join(MACHINES)}> <library>')
  target, library = sys.argv[1:]
  with open(library, 'rb') as f:
    data = f.read()

  machine, machine_name = MACHINES[target]
  if len(data) < 64 or data[:4] != b'\x7fELF':
    fail(f'{library} is not an ELF file')
  if data[4] != 2 or data[5] != 1:
    fail(f'{library} is not a 64-bit little-endian ELF file ({target})')
  (e_type, e_machine, _, _, e_phoff, e_shoff, _, _, e_phentsize, e_phnum, e_shentsize,
   e_shnum, _) = struct.unpack_from('<HHIQQQIHHHHHH', data, 16)
  if e_machine != machine:
    fail(f'{library} is for ELF machine {e_machine}, not {machine} ({machine_name}, {target})')
  if e_type != 3:
    fail(f'{library} is not a shared object (ELF type {e_type})')

  # Program headers: the LOAD segments' alignment.
  alignments = set()
  for i in range(e_phnum):
    p_type, _, _, _, _, _, _, p_align = struct.unpack_from('<IIQQQQQQ', data,
                                                           e_phoff + i * e_phentsize)
    if p_type == PT_LOAD:
      alignments.add(p_align)
  if not alignments:
    fail(f'{library} has no LOAD segment')
  short = sorted(a for a in alignments if a % PAGE)
  if short:
    fail(f'{library}: LOAD segments aligned to {", ".join(str(a) for a in short)} bytes, '
         f'not to 16 KB ({PAGE}): it would not load on a device with 16 KB pages')

  # Section headers: the dynamic symbols and the dynamic section, each with
  # its string table.
  sections = [
      struct.unpack_from('<IIQQQQIIQQ', data, e_shoff + i * e_shentsize) for i in range(e_shnum)
  ]

  def strings_of(section):
    link = sections[section[6]]
    return link[4]  # sh_offset of the linked string table

  exports = []
  needed = []
  for section in sections:
    sh_type, sh_offset, sh_size, sh_entsize = section[1], section[4], section[5], section[9]
    if sh_type == SHT_DYNSYM:
      names = strings_of(section)
      for offset in range(sh_offset, sh_offset + sh_size, sh_entsize):
        st_name, st_info, _, st_shndx, _, _ = struct.unpack_from('<IBBHQQ', data, offset)
        if st_shndx != SHN_UNDEF and st_info >> 4 in (1, 2):  # defined, global or weak
          exports.append(string_at(data, names + st_name))
    elif sh_type == SHT_DYNAMIC:
      names = strings_of(section)
      for offset in range(sh_offset, sh_offset + sh_size, sh_entsize):
        d_tag, d_val = struct.unpack_from('<qQ', data, offset)
        if d_tag == DT_NEEDED:
          needed.append(string_at(data, names + d_val))
  if not exports:
    fail(f'{library} has no dynamic symbol table')

  jni = sorted(n for n in exports if n.startswith('Java_') or n in ('JNI_OnLoad', 'JNI_OnUnload'))
  if jni:
    fail(f'{library} exports JNI functions: {", ".join(jni)}')
  others = sorted(set(needed) - SYSTEM_LIBRARIES)
  if others:
    fail(f'{library} needs {", ".join(others)}; it may need only '
         f'{", ".join(sorted(SYSTEM_LIBRARIES))}')

  print(f'{library}: {target} ({machine_name}), LOAD segments aligned to 16 KB, '
        f'{len(exports)} exports and no JNI function, needs {" ".join(sorted(needed))}: ok')


if __name__ == '__main__':
  main()
