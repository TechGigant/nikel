#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Extract the GPS DSP firmware image(s) embedded in MediaTek's libmnl.so.

We do not ship the firmware; the user points this at the stock libmnl.so
(/system/lib/libmnl.so of the stock system image, e.g. from Xiaomi's fastboot archive).

Image layout (from _BootDSP_UART_V2 in libmnl, Ghidra FUN_000162ec, see
the boot sequence):

  off 0  u16 LE  code_size   in 16-bit words
  off 2  u16 LE  start_addr  DSP load address (word address)
  off 4  u16 LE  exec_addr   DSP entry address
  off 6  u16 LE  cipher_key  passed to the boot ROM in the stage-1 message
  off 8  code_size*2 bytes of (ciphered) DSP code, sent to the chip unchanged

  total length = 8 + 2*code_size bytes.  The last bytes of the code are the
  NUL-terminated version string, e.g. "MT6797_DSP_0057_0126".  Images are
  byte arrays (no alignment) placed back to back in .rodata.

Boundary rule used here (verified for every image in the stock library):
an image ends right after a NUL-terminated string matching
MTxxxx[x]_DSP_xxxx_xxxx; its start is the offset o < end for which
8 + 2*u16(o) == end - o.  For the stock nikel library the MT6797 image is
file offset 0x1d8311, length 0xf008 (61448) bytes, which is exactly the
pointer/length pair libmnl itself uses for chip key 0xFFFF6797, version 0xF0
(image pointer loaded at vaddr 0x656e, length constant 0xf008 at vaddr 0x668a,
inside the boot function at vaddr 0x62ec).

usage:
  extract_dsp_fw.py libmnl.so --list
  extract_dsp_fw.py libmnl.so [--chip MT6797] [-o mt6797_gps_dsp.bin]
"""
import argparse, hashlib, re, struct, sys

VER = re.compile(rb'MT\d{4}M?_DSP_[0-9A-Z]{4}_[0-9A-Z]{4}\x00')


def find_images(data):
    out = []
    for m in VER.finditer(data):
        end = m.end()  # one past the NUL
        best = None
        # images in libmnl are 0x8000..0x10000 bytes long; search a generous window
        for o in range(max(0, end - 0x20000), end - 8):
            n = struct.unpack_from('<H', data, o)[0]
            if 8 + 2 * n == end - o:
                start, exe, key = struct.unpack_from('<HHH', data, o + 2)
                if exe >= start and exe - start < 0x100:
                    best = (o, end - o, n, start, exe, key)
                    break
        if best:
            out.append(best + (m.group()[:-1].decode(),))
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('lib')
    ap.add_argument('--list', action='store_true')
    ap.add_argument('--chip', default='MT6797')
    ap.add_argument('-o', '--out')
    a = ap.parse_args()
    data = open(a.lib, 'rb').read()
    if data[:4] != b'\x7fELF':
        sys.exit('not an ELF file')
    imgs = find_images(data)
    if a.list or not imgs:
        print('file_off   length  code_words start  exec   key    version')
        for o, ln, n, s, e, k, v in imgs:
            print(f'0x{o:06x}  0x{ln:05x}  0x{n:04x}     0x{s:04x} 0x{e:04x} 0x{k:04x} {v}')
        if not imgs:
            sys.exit('no DSP image found')
        if a.list:
            return
    sel = [i for i in imgs if i[6].startswith(a.chip + '_DSP_')]
    if not sel:
        sys.exit(f'no image whose version string starts with {a.chip}_DSP_')
    if len(sel) > 1:
        print('warning: several matches, taking the first', file=sys.stderr)
    o, ln, n, s, e, k, v = sel[0]
    blob = data[o:o + ln]
    out = a.out or f'{v.lower()}.bin'
    open(out, 'wb').write(blob)
    print(f'{v}: file offset 0x{o:x}, {ln} bytes (header 8 + code {2*n}), start 0x{s:04x}, '
          f'exec 0x{e:04x}, cipher_key 0x{k:04x}, fragments of 1400 B: {(ln + 1399) // 1400} (before splitting)')
    print(f'sha256 {hashlib.sha256(blob).hexdigest()} -> {out}')


if __name__ == '__main__':
    main()
