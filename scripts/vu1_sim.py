#!/usr/bin/env python3
"""Small VU1 simulator and hazard checker for the strip world programs, and an output comparison between two of them.

    python scripts/vu1_sim.py                     compare vu1_world_pipe3.vsm with vu1_world_pipe2.vsm, print cycles
    python scripts/vu1_sim.py --runs 2000         more random runs

It runs the .vsm text itself (the subset of VU1 these programs use). Pipeline model: FMAC / LQ / MFIR / ILW results are
interlocked (4 cycles); DIV gives Q after 7 and Q is not interlocked (WAITQ is); CLIPW reaches the clip flags after 4 and they
are not interlocked; an integer result is usable by the next pair, except by a branch. Arithmetic is IEEE single with denormals
and infinities clamped: not the VU's rounding, which does not matter here because both programs do the same operations.
Not modelled: MAC/status flags (unused by these programs), VIF, GIF arbitration, XGKICK stalls.
SPDX-License-Identifier: GPL-3.0-only
"""
import argparse
import math
import os
import random
import re
import struct
import sys

FMAX = 3.4028234663852886e38
F = 'xyzw'


def tof(bits):
    e = (bits >> 23) & 0xFF
    if e == 0:
        return 0.0
    if e == 255:
        return -FMAX if bits >> 31 else FMAX
    return struct.unpack('<f', struct.pack('<I', bits))[0]


def tob(v):
    if v != v:
        v = FMAX
    v = max(-FMAX, min(FMAX, v))
    b = struct.unpack('<I', struct.pack('<f', v))[0]
    return b & 0x80000000 if not (b >> 23) & 0xFF else b


def s32(b):
    return b - (1 << 32) if b >> 31 else b


LOWER = re.compile(r'\s(nop|lqi|lq|sqi|sq|ilw|isw|iaddiu|isubiu|iadd|isub|iand|ior|ibne|ibeq|b|fcand|mfir|move|div|waitq|xtop|xitop|xgkick)'
                   r'(\[e\])?(\.\w+)?(?=\s|$)')


def parse(path):
    """[(upper, lower, ebit)], {label: pair index}. An instruction is (mnemonic, field string, [operands])."""
    code, labels = [], {}
    for line in open(path):
        line = line.split(';')[0].strip()
        if not line or line.startswith('.'):
            continue
        if line.endswith(':'):
            labels[line[:-1]] = len(code)
            continue
        first = line.split()[0]
        m = LOWER.search(line, len(first))
        if not m:
            sys.exit('%s: no lower instruction in %r' % (path, line))
        parts = [line[:m.start()].strip(), line[m.start():].strip()]
        pair = []
        for p in parts:
            head, _, rest = p.partition(' ')
            ebit = head.endswith('[e]')
            head = head.replace('[e]', '')
            name, _, fields = head.partition('.')
            pair.append((name, fields, [a.strip() for a in rest.split(',')] if rest else []))
            if ebit:
                pair.append('e')
        ebit = 'e' in pair
        pair = [p for p in pair if p != 'e']
        code.append((pair[0], pair[1], ebit))
    return code, labels


def reg(s):
    return int(s[2:4])


BRANCHES = ('ibne', 'ibeq', 'b')


class Vu:
    def __init__(self, code, labels, mem, top, itop):
        self.code, self.labels, self.mem = code, labels, mem
        self.top, self.itop = top, itop
        self.vf = [[0x7F123456 ^ (r << 8) ^ f for f in range(4)] for r in range(32)]   # junk, as left by the run before
        self.vf[0] = [0, 0, 0, tob(1.0)]
        self.vi = [0] + [(0x7000 + 17 * i) for i in range(1, 16)]
        self.acc = [0] * 4
        self.vf_ready = [[0] * 4 for _ in range(32)]
        self.vi_ready = [0] * 16
        self.q = [(0, tob(12345.0))]     # (cycle it lands, value)
        self.clips = []                  # (cycle issued, 6 bits)
        self.stalls = 0
        self.stalled = []
        self.flag_newest_broken = 0      # FCANDs issued after a CLIPW that had not landed yet
        self.errors = []
        self.reads, self.writes = set(), set()
        self.packet = None

    # ------------------------------------------------------------ operands
    def fsrc(self, ins):
        """The VF fields an instruction reads: [(register, field index)]."""
        name, fields, ops = ins
        fl = [F.index(c) for c in fields]
        if name in ('nop', 'xtop', 'xitop', 'xgkick', 'waitq', 'fcand', 'mfir', 'lq', 'lqi', 'ilw', 'isw', 'iaddiu', 'isubiu',
                    'iadd', 'isub', 'iand', 'ior', 'ibne', 'ibeq', 'b'):
            return []
        if name in ('sq', 'sqi'):
            return [(reg(ops[0]), i) for i in fl]
        if name == 'move':
            return [(reg(ops[1]), i) for i in fl]
        if name == 'div':
            return [(reg(ops[1]), F.index(ops[1][-1])), (reg(ops[2]), F.index(ops[2][-1]))]
        if name in ('itof0', 'ftoi0'):
            return [(reg(ops[1]), i) for i in fl]
        if name == 'clipw':
            return [(reg(ops[0]), 0), (reg(ops[0]), 1), (reg(ops[0]), 2), (reg(ops[1]), 3)]
        if name in ('opmula', 'opmsub'):
            return [(reg(ops[k]), i) for k in (1, 2) for i in (0, 1, 2)]
        out = [(reg(ops[1]), i) for i in fl]
        t = ops[2]
        if t != 'Q':
            bc = self.bc(name)
            out += [(reg(t), F.index(bc))] if bc else [(reg(t), i) for i in fl]
        return out

    @staticmethod
    def bc(name):
        for base in ('mulax', 'madday', 'maddaz', 'maddw'):
            if name == base:
                return name[-1]
        for base in ('mul', 'add', 'sub', 'maxx', 'mini'):
            if name.startswith(base) and name != base and name[-1] in F:
                return name[-1]
        if name == 'maxx':
            return 'x'
        return None

    def isrc(self, ins):
        name, _, ops = ins
        def base(s):
            m = re.search(r'\((vi\d+)', s)
            return reg(m.group(1))
        if name in ('lq', 'ilw'):
            return [base(ops[1])]
        if name == 'lqi':
            return [base(ops[1])]
        if name in ('sq', 'sqi'):
            return [base(ops[1])]
        if name == 'isw':
            return [reg(ops[0]), base(ops[1])]
        if name in ('iaddiu', 'isubiu'):
            return [reg(ops[1])]
        if name in ('iadd', 'isub', 'iand', 'ior'):
            return [reg(ops[1]), reg(ops[2])]
        if name in ('ibne', 'ibeq'):
            return [reg(ops[0]), reg(ops[1])]
        if name == 'mfir':
            return [reg(ops[1])]
        if name == 'xgkick':
            return [reg(ops[0])]
        return []

    # ------------------------------------------------------------ run
    def run(self):
        pc, cycle, pending, after_e = 0, 0, None, False
        prev_vi = set()
        while True:
            upper, lower, ebit = self.code[pc]
            start = cycle
            for ins in (upper, lower):
                for r, f in self.fsrc(ins):
                    if r:
                        cycle = max(cycle, self.vf_ready[r][f])
                for r in self.isrc(ins):
                    cycle = max(cycle, self.vi_ready[r])
            if lower[0] in ('waitq', 'div'):
                cycle = max(cycle, self.q[-1][0])
            self.stalls += cycle - start
            if cycle != start and len(self.stalled) < 8:
                self.stalled.append((pc, cycle - start, upper, lower))
            if lower[0] in BRANCHES and prev_vi & set(self.isrc(lower)):
                self.errors.append('pair %d: branch reads an integer written by the pair before' % pc)
            uw = self.upper(upper, cycle, pc)
            lw, vi_written, jump = self.lower(lower, cycle, pc, upper)
            if uw and lw and uw[0] == lw[0]:
                self.errors.append('pair %d: both pipes write vf%02d' % (pc, uw[0]))
            if uw and lower[0] not in ('nop',) and any(r == uw[0] and r for r, f in self.fsrc(lower)):
                self.errors.append('pair %d: lower reads the vf the upper writes' % pc)
            for w in (uw, lw):   # applied after both have read
                if w and w[0]:
                    r, values, ready = w
                    for f, v in values:
                        self.vf[r][f] = v
                        self.vf_ready[r][f] = ready
            prev_vi = vi_written
            cycle += 1
            if after_e:
                self.cycles = cycle
                return self
            after_e = ebit
            nxt = pc + 1
            if pending is not None:
                nxt, pending = pending, None
            if jump is not None:
                pending = jump
            pc = nxt
            if cycle > 100000:
                raise RuntimeError('runaway')

    def qval(self, cycle):
        for t, v in reversed(self.q):
            if t <= cycle:
                return v

    def upper(self, ins, cycle, pc):
        name, fields, ops = ins
        if name == 'nop':
            return None
        fl = [F.index(c) for c in fields]
        V = self.vf
        if name == 'clipw':
            s, w = V[reg(ops[0])], abs(tof(V[reg(ops[1])][3]))
            bits = 0
            for i in range(3):
                v = tof(s[i])
                bits |= (v > w) << (2 * i) | (v < -w) << (2 * i + 1)
            self.clips.append((cycle, bits))
            return None
        if name in ('opmula', 'opmsub'):
            s, t = [tof(x) for x in V[reg(ops[1])]], [tof(x) for x in V[reg(ops[2])]]
            p = [s[1] * t[2], s[2] * t[0], s[0] * t[1]]
            p = [tof(tob(x)) for x in p]
            if name == 'opmula':
                for i in range(3):
                    self.acc[i] = tob(p[i])
                return None
            return reg(ops[0]), [(i, tob(tof(self.acc[i]) - p[i])) for i in range(3)], cycle + 4
        if name in ('itof0', 'ftoi0'):
            out = []
            for i in fl:
                b = V[reg(ops[1])][i]
                if name == 'itof0':
                    out.append((i, tob(float(s32(b)))))
                else:
                    x = max(-2147483648.0, min(2147483647.0, tof(b)))
                    out.append((i, int(x) & 0xFFFFFFFF))
            return reg(ops[0]), out, cycle + 4
        bc = self.bc(name)
        base = name[:-1] if bc else name
        if name.endswith('q'):
            base = name[:-1]
        if name in ('mulax', 'madday', 'maddaz', 'maddw'):
            base = name[:-1]
        s = V[reg(ops[1])]
        out = []
        for i in fl:
            a = tof(s[i])
            if ops[2] == 'Q':
                b = tof(self.qval(cycle))
            else:
                b = tof(V[reg(ops[2])][F.index(bc) if bc else i])
            if base == 'mul':
                r = a * b
            elif base == 'add':
                r = a + b
            elif base == 'sub':
                r = a - b
            elif base == 'max':
                r = max(a, b)
            elif base == 'mini':
                r = min(a, b)
            elif base in ('mula', 'madda', 'madd'):
                p = tof(tob(a * b))
                r = p if base == 'mula' else tof(self.acc[i]) + p
            else:
                raise RuntimeError('upper op %s' % name)
            out.append((i, tob(r)))
        if ops[0] == 'ACC':
            for i, v in out:
                self.acc[i] = v
            return None
        return reg(ops[0]), out, cycle + 4

    def lower(self, ins, cycle, pc, upper):
        name, fields, ops = ins
        fl = [F.index(c) for c in fields]
        vi, vf_w, written, jump = self.vi, None, set(), None

        def seti(r, v, lat=1):
            if r:
                vi[r] = v & 0xFFFF
                self.vi_ready[r] = cycle + lat
                written.add(r)

        def addr(s):
            off, b, inc = re.match(r'(-?\w*)\((vi\d+)(\+\+)?\)', s).groups()
            off = int(off, 0) if off else 0
            return (vi[reg(b)] + off) & 0x3FF, reg(b), inc

        if name in ('nop', 'waitq'):
            pass
        elif name == 'xtop':
            seti(reg(ops[0]), self.top)
        elif name == 'xitop':
            seti(reg(ops[0]), self.itop)
        elif name in ('lq', 'lqi'):
            a, b, inc = addr(ops[1])
            self.reads.add(a)
            vf_w = reg(ops[0]), [(i, self.mem[a][i]) for i in fl], cycle + 4
            if inc:
                seti(b, vi[b] + 1)
        elif name in ('sq', 'sqi'):
            a, b, inc = addr(ops[1])
            self.writes.add(a)
            if self.packet is not None:
                self.errors.append('pair %d: store after XGKICK' % pc)
            for i in fl:
                self.mem[a][i] = self.vf[reg(ops[0])][i]
            if inc:
                seti(b, vi[b] + 1)
        elif name == 'ilw':
            a, _, _ = addr(ops[1])
            seti(reg(ops[0]), self.mem[a][fl[0]], 4)
        elif name == 'isw':
            a, _, _ = addr(ops[1])
            self.writes.add(a)
            for i in fl:
                self.mem[a][i] = vi[reg(ops[0])]
        elif name in ('iaddiu', 'isubiu'):
            imm = int(ops[2], 0)
            seti(reg(ops[0]), vi[reg(ops[1])] + (imm if name == 'iaddiu' else -imm))
        elif name in ('iadd', 'isub', 'iand', 'ior'):
            a, b = vi[reg(ops[1])], vi[reg(ops[2])]
            seti(reg(ops[0]), {'iadd': a + b, 'isub': a - b, 'iand': a & b, 'ior': a | b}[name])
        elif name == 'fcand':
            cf = 0
            for t, bits in self.clips:
                if t <= cycle - 4:
                    cf = ((cf << 6) | bits) & 0xFFFFFF
            if any(cycle - 4 < t < cycle for t, _ in self.clips[-3:]):
                self.flag_newest_broken += 1
            seti(1, 1 if cf & int(ops[1], 0) else 0)
        elif name == 'mfir':
            v = vi[reg(ops[1])]
            v = v | 0xFFFF0000 if v & 0x8000 else v
            vf_w = reg(ops[0]), [(i, v) for i in fl], cycle + 4
        elif name == 'move':
            vf_w = reg(ops[0]), [(i, self.vf[reg(ops[1])][i]) for i in fl], cycle + 4
        elif name == 'div':
            den = tof(self.vf[reg(ops[2])][F.index(ops[2][-1])])
            num = tof(self.vf[reg(ops[1])][F.index(ops[1][-1])])
            r = num / den if den else math.copysign(FMAX, den)
            self.q.append((cycle + 7, tob(r)))
        elif name in ('ibne', 'ibeq'):
            eq = vi[reg(ops[0])] == vi[reg(ops[1])]
            if eq == (name == 'ibeq'):
                jump = self.labels[ops[2]]
        elif name == 'b':
            jump = self.labels[ops[0]]
        elif name == 'xgkick':
            a = vi[reg(ops[0])]
            n = self.mem[a][0] & 0x7FFF
            self.packet = [list(self.mem[(a + k) & 0x3FF]) for k in range(1 + 3 * n)]
        else:
            raise RuntimeError('lower op %s' % name)
        return vf_w, written, jump


def random_case(rng, n, fade):
    """VU data memory and TOP for one run of n strip vertices seen by a random camera."""
    mem = [[rng.getrandbits(32) for _ in range(4)] for _ in range(1024)]
    top = rng.choice((0, 433))

    def qw(a, vals):
        mem[a] = [tob(v) for v in vals]
    fx, fy, cx, cy = rng.uniform(200, 900), rng.uniform(200, 900), 320.0, 224.0
    near = rng.choice((0.05, 0.1, 2.0))
    yaw, pitch = rng.uniform(0, 6.3), rng.uniform(-1.2, 1.2)
    fwd = (math.sin(yaw) * math.cos(pitch), math.sin(pitch), math.cos(yaw) * math.cos(pitch))
    right = (math.cos(yaw), 0.0, -math.sin(yaw))
    up = (fwd[1] * right[2] - fwd[2] * right[1], fwd[2] * right[0] - fwd[0] * right[2], fwd[0] * right[1] - fwd[1] * right[0])
    ext = [rng.uniform(1e-5, 3e-4) for _ in range(3)]
    dist = rng.choice((-2.0, 0.0, 1.0, 4.0, 20.0, 200.0))
    origin = [fwd[k] * dist + rng.uniform(-3, 3) for k in range(3)]
    for c in range(3):
        col = [basis[c] * ext[c] for basis in (right, up, fwd)]
        qw(900 + c, (16 * fx * col[0], -16 * fy * col[1], 0.0, col[2]))
    cam = [sum(origin[k] * basis[k] for k in range(3)) for basis in (right, up, fwd)]
    qw(903, (16 * fx * cam[0], -16 * fy * cam[1], rng.uniform(100, 100000), cam[2]))
    qw(904, (rng.uniform(-0.01, 0.01), rng.uniform(-0.01, 0.01), 1.5, 0.0))
    mem[905] = [rng.getrandbits(32) for _ in range(4)]
    qw(906, (1728.0 * 16 + 16 * cx, 1824.0 * 16 + 16 * cy, rng.uniform(0, 60000), 0.0))
    guard = rng.choice((300.0, 1700.0))
    qw(907, (1 / (16 * guard), 1 / (16 * guard), 1.0, 1.0))
    a, b = (rng.uniform(1.0, 3.0), rng.uniform(0.001, 0.3)) if fade else (1.0, 0.0)
    qw(908, (-b, a, 2 * near, 0.0))
    mem[909] = [0x22, 1 if fade else 0, 0, 0]
    spread = rng.choice((30, 600, 8000, 65535))
    at = [rng.randrange(65536) for _ in range(3)]
    since = 0
    pts = []
    for v in range(n):
        if v == 0 or rng.random() < 0.12:
            since = 0
            at = [rng.randrange(65536) for _ in range(3)]
        if pts and rng.random() < 0.05:
            p = list(rng.choice(pts[-2:]))          # a degenerate triangle
        else:
            p = [max(0, min(65535, at[k] + rng.randrange(-spread, spread + 1))) for k in range(3)]
        pts.append(p)
        code = 0 if since < 2 else (1 if since % 2 == 0 else 2)
        if since >= 2 and rng.random() < 0.05:
            code = 0
        since += 1
        mem[top + v] = [p[0], p[1], p[2], code]
        mem[top + 72 + v] = [rng.randrange(-32768, 32768) & 0xFFFFFFFF, rng.randrange(-32768, 32768) & 0xFFFFFFFF,
                             rng.getrandbits(32), rng.getrandbits(32)]
        mem[top + 144 + v] = [rng.randrange(256) for _ in range(4)]
    return mem, top


def check_run(prog, mem, top, n):
    vu = Vu(prog[0], prog[1], [list(q) for q in mem], top, n).run()
    out = range(top + 216, top + 217 + 3 * n)
    for a in vu.writes:
        if not (a in out or top <= a < top + 217):   # pipe2 also uses its input slots as scratch
            vu.errors.append('store outside this half of the buffer: %d' % a)
    for a in vu.reads:
        if not (900 <= a < 910 or top <= a < top + 216):
            vu.errors.append('load outside this run: %d' % a)
    if vu.packet is None or len(vu.packet) != 1 + 3 * n:
        vu.errors.append('no packet of %d vertices' % n)
    return vu


def differences(a, b, n):
    bad = []
    if a.packet[0] != b.packet[0]:
        bad.append('tag')
    for v in range(n):
        for k, name, fields in ((1, 'ST', 3), (2, 'RGBAQ', 4), (3, 'XYZ2', 4)):   # the GS ignores the fourth word of ST
            x, y = a.packet[3 * v + k], b.packet[3 * v + k]
            if x[:fields] != y[:fields]:
                bad.append('vertex %d %s %s / %s' % (v, name, x[:fields], y[:fields]))
    return bad


def main():
    here = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'src', 'renderer')
    ap = argparse.ArgumentParser()
    ap.add_argument('--ref', default=os.path.join(here, 'vu1_world_pipe2.vsm'))
    ap.add_argument('--new', default=os.path.join(here, 'vu1_world_pipe3.vsm'))
    ap.add_argument('--runs', type=int, default=400)
    ap.add_argument('--seed', type=int, default=1)
    a = ap.parse_args()
    ref, new = parse(a.ref), parse(a.new)
    rng = random.Random(a.seed)
    cycles, failed, drawn, total = {}, 0, 0, 0
    worst = [0, 0]
    for run in range(a.runs):
        fade = run % 2
        n = 4 * (run // 2 % 18 + 1)
        mem, top = random_case(rng, n, fade)
        r, w = check_run(ref, mem, top, n), check_run(new, mem, top, n)
        bad = r.errors + w.errors
        if not bad:
            bad = differences(r, w, n)
        if any(x >= top and x < top + 216 for x in w.writes):
            bad.append('the new program writes its input')
        if w.stalls:
            bad.append('%d stall cycles %s' % (w.stalls, w.stalled[:3]))
        if w.flag_newest_broken:
            bad.append('%d flag reads after a CLIPW in flight' % w.flag_newest_broken)
        if bad:
            failed += 1
            if failed <= 5:
                print('run %d n=%d fade=%d: %s' % (run, n, fade, bad[:6]))
        else:
            drawn += sum(not w.packet[3 * v + 3][3] & 0x8000 for v in range(n))
            total += n
            cycles.setdefault((fade, n), (r.cycles, w.cycles, r.stalls))
            worst[0] += r.cycles
            worst[1] += w.cycles
    print('%d runs, %d failed; %.1f%% of compared vertices draw a triangle' % (a.runs, failed, 100.0 * drawn / max(total, 1)))
    print('program sizes: ref %d pairs, new %d pairs' % (len(ref[0]), len(new[0])))
    for fade in (0, 1):
        print('%s: vertices, cycles ref -> new (ref stalls)' % ('fade' if fade else 'no fade'))
        for n in (4, 8, 24, 48, 72):
            if (fade, n) in cycles:
                r, w, s = cycles[fade, n]
                print('  %2d  %5d -> %5d  (%d)   %.1f -> %.1f a vertex' % (n, r, w, s, r / n, w / n))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
