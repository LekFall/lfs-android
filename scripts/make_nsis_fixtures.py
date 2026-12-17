#!/usr/bin/env python3
"""Generate tiny synthetic NSIS (solid LZMA) installers for test_nsis.

Produces, in the output directory:
  nsis2_ansi.exe, nsis3_ansi.exe, nsis3_unicode.exe  - same payload, 3 string formats
  evil_traversal.exe                                   - File "..\\evil.txt"
  manifest.txt                                         - "<relpath> <size> <fnv1a64 hex>"

The files are NOT real installers (no PE code); they only contain what the
extractor reads: FirstHeader + solid LZMA stream with header and file records.
"""
import lzma
import os
import random
import struct
import sys


def fnv1a64(data: bytes) -> int:
    h = 0xCBF29CE484222325
    for b in data:
        h ^= b
        h = (h * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


class Strings:
    def __init__(self, mode):
        self.mode = mode
        self.buf = bytearray()
        self.unit = 2 if mode == 'u3' else 1
        self._put_unit(0)  # offset 0 is the empty string (and marks Unicode)
        if mode != 'u3':
            self.buf = bytearray(b'\x00')

    def _put_unit(self, v):
        if self.unit == 2:
            self.buf += struct.pack('<H', v)
        else:
            self.buf.append(v)

    def add(self, parts):
        """parts: list of str | ('var', n) | ('shell', a, b)"""
        off = len(self.buf) // self.unit
        for p in parts:
            if isinstance(p, str):
                for ch in p:
                    c = ord(ch)
                    if self.mode == 'u3':
                        self.buf += ch.encode('utf-16-le')
                    else:
                        self.buf.append(c)
            elif p[0] == 'var':
                n = p[1]
                lo, hi = n & 0x7F, (n >> 7) & 0x7F
                if self.mode == 'n2':
                    self.buf += bytes([253, lo | 0x80, hi | 0x80])
                elif self.mode == 'n3':
                    self.buf += bytes([3, lo | 0x80, hi | 0x80])
                else:
                    self.buf += struct.pack('<HH', 3, (lo | 0x80) | ((hi | 0x80) << 8))
            elif p[0] == 'shell':
                if self.mode == 'n2':
                    self.buf += bytes([254, p[1], p[2]])
                elif self.mode == 'n3':
                    self.buf += bytes([2, p[1], p[2]])
                else:
                    self.buf += struct.pack('<HH', 2, p[1] | (p[2] << 8))
        self._put_unit(0)
        return off


INSTDIR, OUTDIR, SPEC, PLUGINSDIR = 21, 22, 31, 26


def build(mode, files_spec, path):
    """files_spec: list of ops; see below. Returns manifest dict."""
    st = Strings(mode)
    entries = []
    records = bytearray()
    positions = {}

    def record(data):
        if id(data) in positions:
            return positions[id(data)]
        pos = len(records)
        records.extend(struct.pack('<I', len(data)))
        records.extend(data)
        positions[id(data)] = pos
        return pos

    for op in files_spec:
        if op[0] == 'outpath':
            off = st.add(op[1])
            entries.append((11, off, 1, 0, 0, 0, 0))
        elif op[0] == 'createdir':
            off = st.add(op[1])
            entries.append((11, off, 0, 0, 0, 0, 0))
        elif op[0] == 'assign_spec_outdir':
            off = st.add([('var', OUTDIR)])
            entries.append((25, SPEC, off, 0, 0, 0, 0))
        elif op[0] == 'file':
            off = st.add(op[1])
            pos = record(op[2])
            mt = op[3] if len(op) > 3 else None
            lo, hi = (0xFFFFFFFF, 0xFFFFFFFF)
            if mt:
                ft = (mt + 11644473600) * 10000000
                lo, hi = ft & 0xFFFFFFFF, ft >> 32
            entries.append((20, 1, off, pos, lo, hi, 0xFFFFFFFF))
        else:
            raise ValueError(op)
    entries.append((1, 0, 0, 0, 0, 0, 0))

    ent_off = 68
    ent_bytes = b''.join(struct.pack('<7I', *e) for e in entries)
    str_off = ent_off + len(ent_bytes)
    lang_off = str_off + len(st.buf)
    hdr = bytearray(struct.pack('<I', 0x80))
    blocks = [(68, 0), (68, 0), (ent_off, len(entries)), (str_off, 0), (lang_off, 0),
              (lang_off, 0), (0, 0), (0, 0)]
    for b in blocks:
        hdr += struct.pack('<II', *b)
    assert len(hdr) == 68
    hdr += ent_bytes + st.buf
    stream = struct.pack('<I', len(hdr)) + bytes(hdr) + bytes(records)

    alone = lzma.compress(stream, format=lzma.FORMAT_ALONE,
                          filters=[{'id': lzma.FILTER_LZMA1, 'dict_size': 1 << 20,
                                    'lc': 3, 'lp': 0, 'pb': 2}])
    payload = alone[:5] + alone[13:]
    arc_len = 28 + len(payload) + 4  # + trailing CRC32 slot
    first = struct.pack('<I', 0) + struct.pack('<I', 0xDEADBEEF) + b'NullsoftInst' + \
        struct.pack('<II', len(hdr), arc_len)
    stub = b'MZ' + b'\x00' * 1022
    with open(path, 'wb') as f:
        f.write(stub + first + payload + b'\x00\x00\x00\x00')


def main(out):
    os.makedirs(out, exist_ok=True)
    rnd = random.Random(1234)
    readme = b'LFS test readme\r\n' * 10
    big = bytes(rnd.getrandbits(8) for _ in range(80_000))
    sub = bytes(rnd.getrandbits(8) for _ in range(5_000))
    empty = b''
    plug = b'PLUGIN' * 100
    shared = bytes(rnd.getrandbits(8) for _ in range(2_000))
    mt = 1_700_000_000
    spec = [
        ('outpath', [('var', PLUGINSDIR)]),
        ('file', ['x.dll'], plug),                               # foreign -> skipped
        ('outpath', [('var', INSTDIR)]),
        ('file', ['README.txt'], readme, mt),
        ('outpath', [('var', INSTDIR), '\\data\\sub']),
        ('file', ['big.bin'], big),
        ('file', ['empty.dat'], empty),
        ('file', [('var', OUTDIR), '\\nested\\deep.bin'], sub),
        ('file', ['C:\\Windows\\foreign.bin'], plug),            # absolute -> skipped
        ('assign_spec_outdir',),
        ('outpath', [('var', INSTDIR), '\\data']),
        ('file', ['shared_a.bin'], shared),
        ('file', ['shared_b.bin'], shared),                      # same record, 2 names
        ('outpath', [('var', SPEC), '\\again']),                 # $_OUTDIR = data/sub
        ('file', ['Z.bin'], sub),
        ('createdir', [('var', INSTDIR), '\\emptydir']),
    ]
    expected = {
        'README.txt': readme,
        'data/sub/big.bin': big,
        'data/sub/empty.dat': empty,
        'data/sub/nested/deep.bin': sub,
        'data/shared_a.bin': shared,
        'data/shared_b.bin': shared,
        'data/sub/again/Z.bin': sub,
    }
    for mode, name in (('n2', 'nsis2_ansi.exe'), ('n3', 'nsis3_ansi.exe'),
                       ('u3', 'nsis3_unicode.exe')):
        build(mode, spec, os.path.join(out, name))
    with open(os.path.join(out, 'manifest.txt'), 'w') as f:
        for p in sorted(expected):
            d = expected[p]
            f.write('%s %d %016x\n' % (p, len(d), fnv1a64(d)))
        f.write('# mtime README.txt %d\n' % mt)
    evil = [('outpath', [('var', INSTDIR)]), ('file', ['..\\evil.txt'], readme)]
    build('n2', evil, os.path.join(out, 'evil_traversal.exe'))
    evil2 = [('outpath', [('var', INSTDIR), '\\a\\..\\..\\up']), ('file', ['f.txt'], readme)]
    build('n2', evil2, os.path.join(out, 'evil_outpath.exe'))


if __name__ == '__main__':
    main(sys.argv[1] if len(sys.argv) > 1 else 'runtime/tests/data')
