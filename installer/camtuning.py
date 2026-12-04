# SPDX-License-Identifier: Apache-2.0
"""Camera tuning file for the mt6797-cam driver, from the stock libcameracustom.so (arm64).

tuning_blob(library bytes, sensor ID) returns struct mt6797_cam_tuning (384 little-endian
words): black level, demosaic, colour matrices, gamma of the ISO 100 preview set.

The tables are found through the exported NSFeature::RAWSensorInfo<ID>::impGetDefaultData():
each memcpy() in it takes its source from an ADRP+ADD pair and its length from MOVZ/MOVK,
and the length names the struct. Struct layout: MediaTek ALPS-MP-M0.MP9
camera_custom_nvram.h (offsets only; this file holds no tuning data).
"""
import re
import struct

MAGIC = 0x5437394d  # "M97T"

SIZES = {'isp': 489632, '3a': 31748}
ISP_REGS = 6780
ISP_MULTI_CCM = 468844
ISP_SMOOTH_CCM = 469616
# table: (offset in ISPRegs, entries, bytes per entry)
REGS = {'DBS': (48, 690, 24), 'OBC': (16608, 138, 32), 'BNR_BPC': (21024, 690, 48),
        'BNR_NR1': (54144, 660, 8), 'BNR_PDC': (59424, 690, 64), 'LSC': (103584, 10, 20),
        'SL2': (103784, 40, 16), 'UDM': (104424, 691, 76), 'CCM': (156940, 4, 24),
        'MDP_CCM': (157036, 4, 24), 'CCM_CFC': (157132, 345, 4), 'GGM': (158512, 5, 1152),
        'IHDR_GGM': (164272, 16, 1152), 'ANR': (182704, 750, 140), 'ANR2': (287704, 750, 72),
        'CCR': (341704, 110, 36), 'BOK': (345664, 100, 12), 'EE': (346864, 710, 76),
        'NR3D': (400824, 460, 124), 'MFB': (457864, 20, 16), 'MIXER3': (458184, 20, 8),
        'LCE': (458344, 630, 4), 'RMM': (460864, 50, 24)}
REG_IDX = ['DBS', 'OBC', 'BNR_BPC', 'BNR_NR1', 'BNR_PDC', 'LSC', 'SL2', 'UDM', 'CCM',
           'MDP_CCM', 'CCM_CFC', 'GGM', 'IHDR_GGM', 'ANR', 'ANR2', 'CCR', 'BOK', 'EE',
           'NR3D', 'MFB', 'MIXER3', 'LCE', 'RMM']
# NSIspTuning::IdxSet<profile, sensor mode, scene, ISO index>::idx (19 x u16)
IDXSET_FIELDS = ['DBS', 'OBC', 'BNR_BPC', 'BNR_NR1', 'BNR_PDC', 'UDM', 'CCM_CFC', 'GGM',
                 'ANR', 'ANR2', 'CCR', 'BOK', 'EE', 'NR3D', 'MFB', 'MIXER3', 'LCE', 'RMM',
                 'SL2']
IDXSET_ISO100 = '_ZN11NSIspTuning6IdxSetILNS_13EIspProfile_TE0ELj0ELj0ELj0EE3idxE'
AAA_AWB = 1472
AWB_LIGHT_GAIN = 224
AWB_D65_GAIN = 84                          # rCalData.rD65Gain
CCM_LIGHTS = ['D65', 'TL84', 'CWF', 'A']   # order of the CCM table
GAIN_LIGHTS = ['Strobe', 'A', 'TL84', 'CWF', 'D65']


class TuningError(Exception):
    pass


class Elf:
    def __init__(self, data):
        self.d = d = data
        if d[:4] != b'\x7fELF' or d[4] != 2 or d[5] != 1:
            raise TuningError('not a little-endian ELF64 file')
        (_, machine, _, _, phoff, shoff, _, _, phentsize, phnum, shentsize, shnum,
         shstrndx) = struct.unpack_from('<HHIQQQIHHHHHH', d, 16)
        if machine != 183:
            raise TuningError('not an arm64 library')
        self.loads = []
        for i in range(phnum):
            p_type, _, off, vaddr, _, filesz, _, _ = \
                struct.unpack_from('<IIQQQQQQ', d, phoff + i * phentsize)
            if p_type == 1:
                self.loads.append((vaddr, off, filesz))
        raw = [struct.unpack_from('<IIQQQQIIQQ', d, shoff + i * shentsize)
               for i in range(shnum)]
        names = raw[shstrndx][4]
        self.sections = {}
        for name, _, _, addr, off, size, _, _, _, _ in raw:
            self.sections.setdefault(self._str(names + name), (addr, off, size))
        self.syms = {}
        self.dynsym = []
        _, ds, dsize = self.sections['.dynsym']
        _, st, _ = self.sections['.dynstr']
        for i in range(dsize // 24):
            name, _, _, shndx, value, size = struct.unpack_from('<IBBHQQ', d, ds + i * 24)
            n = self._str(st + name)
            self.dynsym.append(n)
            if shndx and n:
                self.syms[n] = (value, size)

    def _str(self, off):
        return self.d[off:self.d.index(b'\0', off)].decode('latin-1')

    def read(self, va, n):
        for vaddr, off, filesz in self.loads:
            if vaddr <= va and va + n <= vaddr + filesz:
                return self.d[va - vaddr + off:va - vaddr + off + n]
        raise TuningError('address %#x not in the file' % va)

    def plt_map(self):
        """{PLT stub address: imported symbol}"""
        _, rp, rsize = self.sections['.rela.plt']
        plt, _, psize = self.sections['.plt']
        got2name = {}
        for i in range(rsize // 24):
            r_off, r_info, _ = struct.unpack_from('<QQq', self.d, rp + i * 24)
            got2name[r_off] = self.dynsym[r_info >> 32]
        res = {}
        for va in range(plt, plt + psize - 7, 4):
            i0, i1 = struct.unpack('<II', self.read(va, 8))
            # adrp x16, page; ldr x17, [x16, #imm]
            if (i0 & 0x9F00001F) == 0x90000010 and (i1 & 0xFFC003FF) == 0xF9400211:
                got = (va & ~0xFFF) + adrp_imm(i0) + ((i1 >> 10) & 0xFFF) * 8
                if got in got2name:
                    res[va] = got2name[got]
        return res


def sext(v, bits):
    return v - (1 << bits) if v & (1 << (bits - 1)) else v


def adrp_imm(ins):
    return sext((((ins >> 5) & 0x7FFFF) << 2) | ((ins >> 29) & 3), 21) << 12


def a64_calls(elf, start, size, plt):
    """Linear sweep over one function: (callee, x1, x2) at every BL, with the registers
    tracked through ADRP/ADR/ADD/MOVZ/MOVN/MOVK/MOV as ('abs', va), ('imm', n) or None."""
    regs = [None] * 32
    out = []
    code = elf.read(start, size)
    for k in range(0, size - 3, 4):
        pc = start + k
        ins = struct.unpack_from('<I', code, k)[0]
        rd = ins & 31
        rn = (ins >> 5) & 31
        if (ins & 0x9F000000) == 0x90000000:                 # ADRP
            regs[rd] = ('abs', (pc & ~0xFFF) + adrp_imm(ins))
        elif (ins & 0x9F000000) == 0x10000000:               # ADR
            regs[rd] = ('abs', pc + (adrp_imm(ins) >> 12))
        elif (ins & 0x7F800000) == 0x11000000:               # ADD (imm)
            imm = (ins >> 10) & 0xFFF
            if (ins >> 22) & 1:
                imm <<= 12
            src = regs[rn] if rn != 31 else None
            regs[rd] = (src[0], src[1] + imm) if src else None
        elif (ins & 0x7F800000) == 0x52800000:               # MOVZ
            regs[rd] = ('imm', ((ins >> 5) & 0xFFFF) << (16 * ((ins >> 21) & 3)))
        elif (ins & 0x7F800000) == 0x12800000:               # MOVN
            v = ~(((ins >> 5) & 0xFFFF) << (16 * ((ins >> 21) & 3)))
            regs[rd] = ('imm', v & (0xFFFFFFFFFFFFFFFF if ins >> 31 else 0xFFFFFFFF))
        elif (ins & 0x7F800000) == 0x72800000:               # MOVK
            sh = 16 * ((ins >> 21) & 3)
            cur = regs[rd]
            if cur and cur[0] == 'imm':
                regs[rd] = ('imm', cur[1] & ~(0xFFFF << sh) | (((ins >> 5) & 0xFFFF) << sh))
            else:
                regs[rd] = None
        elif (ins & 0x7FE0FFE0) == 0x2A0003E0:               # MOV (ORR reg, xzr)
            rm = (ins >> 16) & 31
            regs[rd] = regs[rm] if rm != 31 else ('imm', 0)
        elif (ins & 0xFC000000) == 0x94000000:               # BL
            out.append((plt.get(pc + sext(ins & 0x3FFFFFF, 26) * 4), regs[1], regs[2]))
            for r in range(0, 19):                           # caller-saved
                regs[r] = None
        elif rd < 31 and _writes_rd(ins):
            regs[rd] = None
    return out


def _writes_rd(ins):
    # Coarse but safe: an instruction that may write Rd makes it unknown.
    op0 = (ins >> 25) & 0xF
    if op0 in (0b1000, 0b1001, 0b0101, 0b1101):   # data processing
        return not ((ins & 0x1F) == 31 and (ins & 0x20000000))   # cmp/tst
    if op0 & 0b0101 == 0b0100:                    # loads and stores
        if ((ins >> 5) & 31) == 31:               # sp-based: prologue/epilogue
            return False
        return bool(ins & (1 << 22))
    return False


def u32s(b, off, n):
    return list(struct.unpack_from('<%dI' % n, b, off))


def s13(v):
    v &= 0x1FFF
    return v - 0x2000 if v & 0x1000 else v


def locate(elf, sid):
    pat = re.compile(r'_ZNK9NSFeature13RAWSensorInfoILj%dEE17impGetDefaultData' % sid)
    kinds = {v: k for k, v in SIZES.items()}
    plt = elf.plt_map()
    for name, (va, size) in elf.syms.items():
        if not pat.match(name):
            continue
        found = {}
        for callee, x1, x2 in a64_calls(elf, va, size, plt):
            if callee == 'memcpy' and x1 and x1[0] == 'abs' and x2 and x2[0] == 'imm' \
                    and x2[1] in kinds:
                found.setdefault(kinds[x2[1]], elf.read(x1[1], x2[1]))
        return found
    raise TuningError('sensor %#x: no tuning function in the library' % sid)


def check(isp, aaa, sid):
    for what, b in (('ISP', isp), ('3A', aaa)):
        ver, s = struct.unpack_from('<II', b, 0)
        if ver != 1 or s != sid:
            raise TuningError('%s table: version %d, sensor %#x' % (what, ver, s))
    for n, i in zip(REG_IDX, struct.unpack_from('<23H', isp, ISP_REGS)):
        if i >= REGS[n][1]:
            raise TuningError('ISP table: index %s out of range' % n)
    o, c, sz = REGS['CCM']
    for k in range(c):
        w = u32s(isp, ISP_REGS + o + k * sz, 6)
        for row in ((w[0], w[0] >> 16, w[1]), (w[2], w[2] >> 16, w[3]),
                    (w[4], w[4] >> 16, w[5])):
            if abs(sum(s13(x) for x in row) - 512) > 24:
                raise TuningError('ISP table: colour matrix %d does not preserve white' % k)
    o, c, sz = REGS['GGM']
    for k in range(c):
        g = [e & 0x3FF for e in u32s(isp, ISP_REGS + o + k * sz + 576, 144)]
        if any(g[i + 1] < g[i] for i in range(143)):
            raise TuningError('ISP table: gamma %d not monotonic' % k)
    o, c, sz = REGS['OBC']
    for k in range(c):
        if not all(0x100 <= g <= 0x800 for g in u32s(isp, ISP_REGS + o + k * sz, 8)[4:]):
            raise TuningError('ISP table: black level gain %d out of range' % k)
    g = struct.unpack_from('<24i', aaa, AAA_AWB + AWB_LIGHT_GAIN)
    if not all(0 < x < 8192 for x in g):
        raise TuningError('3A table: white balance gains out of range')


def reg_set(isp, table, index):
    o, count, size = REGS[table]
    if index >= count:
        raise TuningError('%s set %d out of range' % (table, index))
    return u32s(isp, ISP_REGS + o + index * size, size // 4)


def pack(elf, isp, aaa, sid):
    idx = dict.fromkeys(IDXSET_FIELDS, 0)
    if IDXSET_ISO100 in elf.syms and elf.syms[IDXSET_ISO100][1] >= 38:
        idx = dict(zip(IDXSET_FIELDS,
                       struct.unpack('<19H', elf.read(elf.syms[IDXSET_ISO100][0], 38))))
    obc = reg_set(isp, 'OBC', idx['OBC'])
    udm = reg_set(isp, 'UDM', idx['UDM'])
    ggm = reg_set(isp, 'GGM', idx['GGM'])
    v = struct.unpack_from('<64i', isp, ISP_MULTI_CCM)      # Poly22
    r_avg, r_std, b_avg, b_std = v[0:4]
    p00, p10, p01, second = v[10:19], v[19:28], v[28:37], v[37:64]
    if any(second):
        raise TuningError('colour matrix polynomial has second-order terms')
    g = struct.unpack_from('<15i', isp, ISP_MULTI_CCM + 256)
    gain = {n: g[3 * k:3 * k + 3] for k, n in enumerate(GAIN_LIGHTS)}
    if any(gain[n][1] != 512 or gain[n][2] <= 0 for n in CCM_LIGHTS):
        raise TuningError('light-source gains not normalised to green')
    smooth = struct.unpack_from('<i', isp, ISP_SMOOTH_CCM)[0]
    poly = bool(smooth) and r_std > 0 and b_std > 0
    # lights in ascending order of R/B gain, the order the driver interpolates in
    lights = sorted(CCM_LIGHTS, key=lambda n: gain[n][0] / gain[n][2])
    d65 = struct.unpack_from('<3i', aaa, AAA_AWB + AWB_D65_GAIN)

    w = [MAGIC, 1, sid, 1 if poly else 0]
    w += obc + udm
    for n in lights:
        w += reg_set(isp, 'CCM', CCM_LIGHTS.index(n))
    for n in lights:
        w += [gain[n][0], gain[n][2]]
    w += [r_avg, r_std, b_avg, b_std]
    w += p00 + p10 + p01
    w += [d65[0], d65[2]]
    w += ggm
    if len(w) != 384:
        raise TuningError('tuning file has %d words' % len(w))
    return b''.join(struct.pack('<I', x & 0xffffffff) for x in w)


def tuning_blob(lib, sid):
    try:
        elf = Elf(lib)
        found = locate(elf, sid)
        if 'isp' not in found or '3a' not in found:
            raise TuningError('sensor %#x: tables not found (library layout changed?)' % sid)
        check(found['isp'], found['3a'], sid)
        return pack(elf, found['isp'], found['3a'], sid)
    except (struct.error, IndexError, KeyError, ValueError) as e:
        raise TuningError('cannot read the library: %r' % e)
