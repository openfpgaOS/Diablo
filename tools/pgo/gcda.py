#!/usr/bin/env python3
#------------------------------------------------------------------------------
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileType: SOURCE
# SPDX-FileCopyrightText: (c) 2026, ThinkElastic <Think@Elastic.com>
#------------------------------------------------------------------------------
"""Two steps around gcov-tool merge-stream (tools/pgo/train.sh).

gcda.py stream CONSOLE OUT DIR  : the hex lines "PGO ..." of a training run as a binary stream; the made-up
                                  object names /<game>-profile/... become files below DIR
gcda.py finish DIR RUNS UNITS   : give every .gcda file the object summary that libgcov would have written (number
                                  of runs, largest arc counter of the program). The freestanding dump leaves it
                                  empty, and GCC would then treat all code as hot. The time stamp becomes a checksum
                                  of the name, so that the files depend on the counts alone.
"""
import re
import struct
import sys
import zlib
from pathlib import Path

KEY = rb'/[a-z0-9]+-profile/'     # the made-up folder that the Makefile gives to -dumpdir


def stream(console, out, folder):
    text = Path(console).read_text(errors='replace')
    data = b''.join(bytes.fromhex(x) for x in re.findall(r'^PGO ([0-9a-f]+)$', text, re.M))
    end = re.search(r'PGO_END units=(\d+) bytes=(\d+)', text)
    assert end and int(end[2]) == len(data), 'incomplete counter stream'
    root = (str(Path(folder).resolve()) + '/').encode()
    new, units, pos = b'', 0, 0
    # record: magic "gcfn", version, length, name with its zero byte
    for m in re.finditer(rb'nfcg(....)(....)(' + KEY + rb')', data, re.S):
        size, = struct.unpack('<I', m[2])
        name = data[m.start() + 12:m.start() + 12 + size]
        assert name.endswith(b'\0') and b'\0' not in name[:-1]
        name = root + name[len(m[3]):]
        Path(name[:-1].decode()).parent.mkdir(parents=True, exist_ok=True)     # gcov-tool does not make folders
        new += data[pos:m.start()] + b'nfcg' + m[1] + struct.pack('<I', len(name)) + name
        pos = m.start() + 12 + size
        units += 1
    assert units == int(end[1]), (units, end[1])
    Path(out).write_bytes(new + data[pos:])
    print(units)


def records(d):
    o = 16
    while o + 8 <= len(d):
        tag, n = struct.unpack_from('<Ii', d, o)
        yield o, tag, n
        o += 8 + max(n, 0)


def finish(folder, runs, units):
    root = Path(folder)
    files = {p: bytearray(p.read_bytes()) for p in sorted(root.rglob('*.gcda'))}
    assert len(files) == int(units), f'{len(files)} counter files, the program has {units} units'
    top = 0
    for d in files.values():
        for o, tag, n in records(d):
            if tag == 0x01a10000 and n > 0:     # arc counters
                top = max(top, *struct.unpack_from(f'<{n // 8}q', d, o + 8))
    for p, d in files.items():
        o, tag, n = next(records(d))
        assert tag == 0xa1000000 and n == 8, p  # object summary comes first
        struct.pack_into('<II', d, o + 8, int(runs), min(top, 0xffffffff))
        struct.pack_into('<I', d, 8, zlib.crc32(str(p.relative_to(root)).encode()))
        p.write_bytes(d)
    print(f'{len(files)} files, largest counter {top}')


{'stream': stream, 'finish': finish}[sys.argv[1]](*sys.argv[2:])
