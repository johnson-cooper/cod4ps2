#!/usr/bin/env python3
"""Generates src/renderer/vu1_world_pipe3.vsm: the strip program as one software-pipelined pass.

    python scripts/vu1_gen_pipe3.py [--tries N]

Every vertex goes through the same FMAC operations, on the same operands, as in vu1_world_pipe2.vsm, so the output packets are
the same bits; only the order across vertices differs. The work of one vertex is written once (below) as a list of operations on
virtual registers. A modulo scheduler gives it an initiation interval of II pairs, registers are assigned for four vertices in
flight, and the schedule is cut into prologue, a four-vertex loop and epilogue. Check the result with scripts/vu1_sim.py.
SPDX-License-Identifier: GPL-3.0-only
"""
import argparse
import os
import random
import sys

FMAC = 4          # pairs before an FMAC / LQ / MFIR result can be read (interlocked)
DIV_LAT = 7       # pairs before Q holds a DIV result (not interlocked; a WAITQ is also paired with the first reader)
CLIP_LAT = 4      # pairs before FCAND sees a CLIPW (not interlocked)
K = 4             # vertices per turn of the loop (a run is a multiple of four)


class Op:
    def __init__(self, name, slot, text, writes=(), reads=(), **kw):
        self.name, self.slot, self.text = name, slot, text
        self.writes = [_ref(w) for w in writes]    # (vreg, fields, distance 0)
        self.reads = [_ref(r) for r in reads]      # (vreg, fields, how many vertices back)
        self.__dict__.update(kw)


def _ref(s):
    """'S.xyz' or 'S@2.xyz' (the S of two vertices before)."""
    name, _, fields = s.partition('.')
    name, _, back = name.partition('@')
    return name, frozenset(fields or 'i'), int(back or 0)


def vertex_ops(fade):
    U = lambda n, t, w=(), r=(), **kw: Op(n, 'U', t, w, r, **kw)
    L = lambda n, t, w=(), r=(), **kw: Op(n, 'L', t, w, r, **kw)
    ops = [
        L('lq_pos', 'lqi.xyzw {P}, (vi04++)', ['P.xyzw']),
        L('lq_uv', 'lqi.xyzw {T}, (vi05++)', ['T.xyzw']),
        L('lq_col', 'lqi.xyzw {C}, (vi06++)', ['C.xyzw']),
        U('itof_pos', 'itof0.xyzw {P}, {P}', ['P.xyzw'], ['P.xyzw']),
        U('itof_uv', 'itof0.xy {T}, {T}', ['T.xy'], ['T.xy']),
        U('mul_uv', 'mul.xy {T}, {T}, vf05', ['T.xy'], ['T.xy']),
        U('t0', 'mulax.xyzw ACC, vf01, {P}x', [], ['P.x'], acc='t'),
        U('t1', 'madday.xyzw ACC, vf02, {P}y', [], ['P.y'], acc='t', after=['t0']),
        U('t2', 'maddaz.xyzw ACC, vf03, {P}z', [], ['P.z'], acc='t', after=['t1']),
        U('t3', 'maddw.xyzw {Cl}, vf04, vf00w', ['Cl.xyzw'], [], acc='t', after=['t2']),
        U('f_sub', 'subz.w {W}, {P}, vf05z', ['W.w'], ['P.w']),
        U('f_mul', 'mul.w {W}, {W}, {P}', ['W.w'], ['W.w', 'P.w']),
        L('div', 'div Q, vf00w, {Cl}w', [], ['Cl.w']),
        U('g_mul', 'mul.xyw {G}, {Cl}, vf08', ['G.xyw'], ['Cl.xyw']),
        U('g_sub', 'subw.z {G}, vf09, {Cl}', ['G.z'], ['Cl.w']),
        U('g_clip', 'clipw.xyz {G}, {G}', [], ['G.xyzw'], clip='g'),
        U('proj', 'mulq.xyz {S}, {Cl}, Q', ['S.xyz'], ['Cl.xyz'], q=True, after=['div']),
        U('ofs', 'add.xyz {S}, {S}, vf07', ['S.xyz'], ['S.xyz']),
        U('st', 'mulq.xy {T}, {T}, Q', ['T.xy'], ['T.xy'], q=True, after=['div']),
        U('stq', 'addq.z {T}, vf00, Q', ['T.z'], [], q=True, after=['div']),
        U('e0', 'sub.xyz {E}, {S}, {S@2}', ['E.xyz'], ['S.xyz', 'S@2.xyz']),
        U('e1', 'sub.xyz {H}, {S@1}, {S@2}', ['H.xyz'], ['S@1.xyz', 'S@2.xyz']),
        U('x0', 'opmula.xyz ACC, {E}, {H}', [], ['E.xyz', 'H.xyz'], acc='x'),
        U('x1', 'opmsub.xyz {X}, {H}, {E}', ['X.xyz'], ['H.xyz', 'E.xyz'], acc='x', after=['x0']),
        U('wind', 'mulw.z {X}, {X}, {W}', ['X.z'], ['X.z', 'W.w']),
        U('b_clip', 'clipw.xyz {X}, vf06', [], ['X.xyz'], clip='b'),
        U('ftoi', 'ftoi0.xyz {I}, {S}', ['I.xyz'], ['S.xyz']),
        # "outside" of this vertex (0/1), then of the three; the newest CLIPW is the one being asked about each time
        L('g_fc', 'fcand vi01, 0x3f', ['v1'], [], flag='g'),
        L('g_keep', 'iaddiu {g}, vi01, 0', ['g'], ['v1']),
        L('or1', 'ior {D}, {g}, {g@1}', ['D'], ['g', 'g@1']),
        L('or2', 'ior {D}, {D}, {g@2}', ['D'], ['D', 'g@2']),
        L('b_fc', 'fcand vi01, 0x10', ['v1'], [], flag='b'),
        L('adc0', 'isub {D}, vi01, {D}', ['D'], ['v1', 'D']),        # drawn - outside
        L('adc1', 'isubiu {D}, {D}, 1', ['D'], ['D']),              # negative unless drawn and inside
        L('adc2', 'iand {D}, {D}, vi11', ['D'], ['D']),             # 0x8000 = XYZ2 ADC
        L('adc3', 'mfir.w {I}, {D}', ['I.w'], ['D']),
        L('sq_st', 'sq.xyzw {T}, {o0}(vi07)', [], ['T.xyzw'], store=0),
        L('sq_col', 'sq.xyzw {C}, {o1}(vi07)', [], ['C.xyzw'], store=1),
        L('sq_xyz', 'sq.xyzw {I}, {o2}(vi07)', [], ['I.xyzw'], store=2),
    ]
    if fade:
        ops += [
            U('fd0', 'mulw.x {F}, vf09, {Cl}', ['F.x'], ['Cl.w']),
            U('fd1', 'addy.x {F}, {F}, vf09', ['F.x'], ['F.x']),
            U('fd2', 'maxx.x {F}, {F}, vf00', ['F.x'], ['F.x']),
            U('fd3', 'miniw.x {F}, {F}, vf00', ['F.x'], ['F.x']),
            U('col_f', 'itof0.w {C}, {C}', ['C.w'], ['C.w']),
            U('col_m', 'mulx.w {C}, {C}, {F}', ['C.w'], ['C.w', 'F.x']),
            U('col_i', 'ftoi0.w {C}, {C}', ['C.w'], ['C.w']),
        ]
        ops.sort(key=lambda o: o.name == 'sq_col')   # keep the list in data order: the store of the colour after its fade
    return ops


def latency(op):
    if op.slot == 'U':
        return FMAC
    return FMAC if op.text.startswith(('lq', 'mfir', 'ilw')) else 1


def dependencies(ops, ii):
    """[(producer, consumer, minimum pairs between them)], in the time of one vertex: a value of the vertex `back` before is
    there back * ii pairs sooner."""
    last_w, readers, deps = {}, {}, []
    for j, op in enumerate(ops):
        for name, fields, back in op.reads:
            if back:
                continue
            for f in fields:
                i = last_w.get((name, f))
                if i is not None:
                    deps.append((i, j, latency(ops[i])))
                readers.setdefault((name, f), []).append(j)
        for name, fields, _ in op.writes:
            for f in fields:
                i = last_w.get((name, f))
                if i is not None and i != j:
                    deps.append((i, j, 1))          # keep the writes of a field in order
                for r in readers.get((name, f), []):
                    if r != j:
                        deps.append((r, j, 1))      # and never overwrite before the last read
                last_w[(name, f)] = j
                readers[(name, f)] = []
        for a in getattr(op, 'after', []):
            deps.append((next(i for i, o in enumerate(ops) if o.name == a), j, 1))
    for j, op in enumerate(ops):
        for name, fields, back in op.reads:
            if back:
                for f in fields:
                    i = last_w[(name, f)]
                    deps.append((i, j, latency(ops[i]) - back * ii))
    return deps


def schedule(ops, ii, rng):
    """One attempt: a pair number for every operation of a vertex, or None. Operation t of vertex v runs at t + v * ii."""
    n = len(ops)
    idx = {o.name: i for i, o in enumerate(ops)}
    deps = dependencies(ops, ii)
    preds = [[] for _ in range(n)]
    succs = [[] for _ in range(n)]
    for a, b, lat in deps:
        preds[b].append((a, lat))
        succs[a].append((b, lat))
    for fc in ('g_fc', 'b_fc'):   # both CLIPW places must be known before a flag read is placed
        for c in ('g_clip', 'b_clip'):
            preds[idx[fc]].append((idx[c], None))
            succs[idx[c]].append((idx[fc], CLIP_LAT))
    height = [0] * n
    for i in _topo(n, succs)[::-1]:
        height[i] = max((lat + height[b] for b, lat in succs[i]), default=0)
    noise = rng.choice((1, 3, 6, 12, 25))
    prio = [height[i] + rng.random() * noise for i in range(n)]
    t = [None] * n
    used = {'U': set(), 'L': set()}
    acc = {}
    waiting = [len(preds[i]) for i in range(n)]
    ready = [i for i in range(n) if not waiting[i]]
    jitter = rng.choice((0.0, 0.05, 0.15, 0.3))
    qread = None
    while ready:
        i = max(ready, key=lambda k: prio[k])
        ready.remove(i)
        op = ops[i]
        lo = max([t[a] + lat for a, lat in preds[i] if lat is not None] + [0])
        hi = lo + ii - 1
        if getattr(op, 'q', False):
            d = t[idx['div']]
            lo, hi = max(lo, d + DIV_LAT, qread or 0), d + ii
        flag = getattr(op, 'flag', None)
        if flag:
            tg, tb = t[idx['g_clip']], t[idx['b_clip']]
            mine = tg if flag == 'g' else tb
            gap = (tb - tg) % ii if flag == 'g' else (tg - tb) % ii
            if gap < CLIP_LAT or ii - gap < CLIP_LAT:
                return None
            lo, hi = max(lo, mine + CLIP_LAT), mine + gap      # after it lands, and not after the next CLIPW
        cands = [c for c in range(lo, hi + 1) if c % ii not in used[op.slot]]
        if op.name == 'proj':   # the first Q reader carries a WAITQ in its lower slot
            cands = [c for c in cands if c % ii not in used['L']]
        kind = getattr(op, 'acc', None)
        if kind:
            ok = []
            for c in cands:
                mine = [t[j] for j in range(n) if t[j] is not None and getattr(ops[j], 'acc', None) == kind] + [c]
                span = range(min(mine), max(mine) + 1)
                if len(span) <= ii and not any({s % ii for s in span} & v for k, v in acc.items() if k != kind):
                    ok.append(c)
            cands = ok
        if not cands:
            return None
        k = 0
        while k + 1 < len(cands) and rng.random() < jitter:
            k += 1
        t[i] = cands[k]
        used[op.slot].add(t[i] % ii)
        if op.name == 'proj':
            used['L'].add(t[i] % ii)
            qread = t[i]
        if kind:
            mine = [t[j] for j in range(n) if t[j] is not None and getattr(ops[j], 'acc', None) == kind]
            acc[kind] = {s % ii for s in range(min(mine), max(mine) + 1)}
        for b, _ in succs[i]:
            waiting[b] -= 1
            if not waiting[b]:
                ready.append(b)
    if None in t:
        return None
    # vi01 carries one flag result at a time
    fcs = [i for i in range(n) if getattr(ops[i], 'flag', None)]
    for f in fcs:
        use = max(t[b] for b, _ in succs[f] if any(r[0] == 'v1' for r in ops[b].reads))
        if use - t[f] >= ii or any((t[o] - t[f]) % ii <= use - t[f] for o in fcs if o != f):
            return None
    if len(used['L']) >= ii:   # one lower slot per II stays free for the loop's own instructions
        return None
    return t


def _topo(n, succs):
    deg = [0] * n
    for s in succs:
        for b, _ in s:
            deg[b] += 1
    out = [i for i in range(n) if not deg[i]]
    for i in out:
        for b, _ in succs[i]:
            deg[b] -= 1
            if not deg[b]:
                out.append(b)
    assert len(out) == n
    return out


OWN_VF = {'S': ['vf10', 'vf11', 'vf12', 'vf13']}                 # screen positions: zeroed at the start, hold nothing else
OWN_VI = {'g': ['vi08', 'vi10', 'vi13', 'vi14']}                 # "outside" bits: the same, only ever 0 or 1
POOL_VF = ['vf%02d' % i for i in range(14, 32)]
POOL_VI = ['vi02', 'vi09', 'vi12', 'vi15']


def allocate(ops, t, ii):
    """vreg -> [register for vertex v % K], or None."""
    period = K * ii
    life = {}
    for i, op in enumerate(ops):
        for name, _, _ in op.writes:
            a, b = life.get(name, (t[i], t[i]))
            life[name] = (min(a, t[i]), max(b, t[i]))
    for i, op in enumerate(ops):
        for name, _, back in op.reads:
            a, b = life[name]
            life[name] = (a, max(b, t[i] + back * ii))
    for a, b in life.values():
        if b - a + 1 >= period:
            return None
    regs, taken = {'v1': ['vi01'] * K}, {}
    items = sorted(((a + r * ii, b - a, name, r) for name, (a, b) in life.items() if name != 'v1' for r in range(K)),
                   key=lambda x: (-x[1], x[0]))
    for start, length, name, r in items:
        isint = name in ('g', 'D')
        own = (OWN_VI if isint else OWN_VF).get(name)
        cells = {(start + k) % period for k in range(length + 1)}
        for reg in own or (POOL_VI if isint else POOL_VF):
            if not taken.setdefault(reg, set()) & cells:
                taken[reg] |= cells
                regs.setdefault(name, [None] * K)[r] = reg
                break
        else:
            return None
    return regs


def search(fade, tries, seed):
    ops = vertex_ops(fade)
    floor = sum(o.slot == 'U' for o in ops)
    rng = random.Random(seed)
    for ii in range(floor, floor + 12):
        best = None
        for _ in range(tries):
            t = schedule(ops, ii, rng)
            if t is None:
                continue
            span = max(t) + 1
            # the four-vertex prologue must reach the steady state: span - II <= A <= 4 * II
            if span - ii > K * ii - ii or (best and span >= best[0]):
                continue
            regs = allocate(ops, t, ii)
            if regs:
                best = (span, t, regs)
        if best:
            return ops, ii, best[1], best[2]
    sys.exit('no schedule found')


class Body:
    """Prologue, loop and epilogue of one schedule."""

    def __init__(self, ops, ii, t, regs, label):
        self.ops, self.ii, self.t, self.regs, self.label = ops, ii, t, regs, label
        self.span = max(t) + 1
        lower = {t[i] % ii for i, o in enumerate(ops) if o.slot == 'L'} | {t[i] % ii for i, o in enumerate(ops) if o.name == 'proj'}
        free = [r for r in range(ii) if r not in lower]
        a = max(self.span - ii, 2)
        while (a - 2) % ii not in free:
            a += 1
        assert a <= K * ii
        self.a = a
        self.inc_at = next(x for x in range(K * ii - 3) if (a + x) % ii in free)   # iaddiu vi07 in the loop
        self.cnt_at = next(x for x in range(self.inc_at + 1, K * ii - 3) if (a + x) % ii in free)

    def pair(self, c, nverts, base):
        """The two instructions at pair c of the flat schedule for nverts vertices; base = output pointer offset now in vi07."""
        up, lo = 'nop', 'nop'
        for i, op in enumerate(self.ops):
            d = c - self.t[i]
            if d < 0 or d % self.ii or d // self.ii >= nverts:
                continue
            v = d // self.ii
            sub = {}
            for name, _, back in op.writes + op.reads:
                key = '%s@%d' % (name, back) if back else name
                sub[key] = self.regs[name][(v - back) % K]
            if hasattr(op, 'store'):
                sub['o%d' % op.store] = str(3 * v + op.store - base)
            text = _fmt(op.text, sub)
            if op.slot == 'U':
                assert up == 'nop'
                up = text
            else:
                assert lo == 'nop'
                lo = text
            if op.name == 'proj':
                assert lo == 'nop'
                lo = 'waitq'
        return up, lo

    def emit(self, out):
        a, ii, label = self.a, self.ii, self.label
        out.append('; ---- %s: II %d pairs a vertex, one vertex spans %d pairs' % (label, ii, self.span))
        out.append(label + ':')
        for c in range(a):
            up, lo = self.pair(c, 4, 0)
            if c == a - 2:
                assert lo == 'nop'
                lo = 'ibeq vi03, vi00, %s_drain' % label
            out.append(_line(up, lo))
        out.append(label + '_loop:')
        for x in range(K * ii):
            up, lo = self.pair(a + x, 8, 12 if x > self.inc_at else 0)
            for at, text in ((self.inc_at, 'iaddiu vi07, vi07, 12'), (self.cnt_at, 'isubiu vi03, vi03, 4'),
                             (K * ii - 2, 'ibne vi03, vi00, %s_loop' % label)):
                if x == at:
                    assert lo == 'nop', (x, lo, text)
                    lo = text
            out.append(_line(up, lo))
        out.append(label + '_drain:')
        for c in range(a, self.span + 3 * ii):
            out.append(_line(*self.pair(c, 4, 0)))


def _fmt(text, sub):
    out, i = '', 0
    while i < len(text):
        if text[i] == '{':
            j = text.index('}', i)
            out += sub[text[i + 1:j]]
            i = j + 1
        else:
            out += text[i]
            i += 1
    return out


def _line(up, lo):
    return '    %-30s %s' % (up, lo)


HEADER = """; CoD4PS2 - VU1 world program for triangle strips, third revision: GENERATED by scripts/vu1_gen_pipe3.py, do not edit.
; Same inputs, constants and output bits as vu1_world_pipe2.vsm (scripts/vu1_sim.py compares them); the input arrays are no
; longer written. One pass: a new vertex starts every II pairs while earlier ones finish (software pipelining), in a loop of four.
;
; Hazard rules the schedule keeps (checked again by scripts/vu1_sim.py): no FMAC, LQ or Q stall anywhere; a Q reader is at least
; 7 pairs after its DIV and before the next one lands (the first also waits with WAITQ); FCAND is at least 4 pairs after the
; CLIPW it asks about and not after the following CLIPW, so no stall can change which result it sees.
;
; Constants vf01-05, vf07-09 as in pipe2; vf06 = 0 until the tag is loaded; vf10-13 the last screen positions, vf14-31 per vertex.
; vi03 vertices left, vi04/05/06 position/uv/colour pointers, vi07 output pointer, vi11 0x8000, vi08/10/13/14 "outside" bits.
; SPDX-License-Identifier: GPL-3.0-only
.vu
.align 4
.global vu1_world_pipe3_start
vu1_world_pipe3_start:"""


def generate(tries, seed):
    bodies = []
    for fade, label in ((False, 'plain'), (True, 'fade')):
        ops, ii, t, regs = search(fade, tries, seed)
        bodies.append(Body(ops, ii, t, regs, label))
    out = HEADER.split('\n')
    setup = [('nop', 'xtop vi02'), ('nop', 'xitop vi03')]
    for i, a in ((1, 900), (2, 901), (3, 902), (4, 903), (5, 904), (7, 906), (8, 907), (9, 908)):
        setup.append(('nop', 'lq.xyzw vf%02d, %d(vi00)' % (i, a)))
    setup += [('nop', 'ilw.y vi12, 909(vi00)'), ('nop', 'iaddiu vi04, vi02, 0'), ('nop', 'iaddiu vi05, vi02, 72'),
              ('nop', 'iaddiu vi06, vi02, 144'), ('nop', 'iaddiu vi07, vi02, 217'), ('nop', 'iaddiu vi11, vi00, 0x7fff'),
              ('sub.xyzw vf06, vf00, vf00', 'iaddiu vi11, vi11, 1'), ('sub.xyzw vf10, vf00, vf00', 'isubiu vi03, vi03, 4'),
              ('sub.xyzw vf11, vf00, vf00', 'iaddiu vi08, vi00, 0'), ('sub.xyzw vf12, vf00, vf00', 'iaddiu vi10, vi00, 0'),
              ('sub.xyzw vf13, vf00, vf00', 'iaddiu vi13, vi00, 0'), ('nop', 'ibne vi12, vi00, fade'), ('nop', 'iaddiu vi14, vi00, 0')]
    out += [_line(*p) for p in setup]
    tail = [('nop', 'lq.xyzw vf06, 905(vi00)'), ('nop', 'xtop vi02'), ('nop', 'xitop vi08'), ('nop', 'iaddiu vi09, vi02, 216'),
            ('nop', 'iadd vi08, vi08, vi11'), ('nop', 'sq.xyzw vf06, 0(vi09)'), ('nop', 'isw.x vi08, 0(vi09)'), ('nop', 'nop'),
            ('nop', 'xgkick vi09'), ('nop', 'nop'), ('nop[e]', 'nop'), ('nop', 'nop')]
    for b in bodies:
        b.emit(out)
        out.append('    ; ---- finish: tag (vertex count | EOP) and kick')
        out += [_line(*p) for p in tail]
    first = out.index('vu1_world_pipe3_start:') + 1
    if sum(not x.lstrip().startswith(';') and not x.endswith(':') for x in out[first:]) % 2:
        out.append(_line('nop', 'nop'))   # MPG data is sent in whole quadwords
    return '\n'.join(out) + '\n', bodies


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--tries', type=int, default=4000)
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('-o', default=os.path.join(os.path.dirname(__file__), '..', 'src', 'renderer', 'vu1_world_pipe3.vsm'))
    a = ap.parse_args()
    text, bodies = generate(a.tries, a.seed)
    with open(a.o, 'w', newline='\n') as f:
        f.write(text)
    for b in bodies:
        print('%s: II=%d span=%d prologue=%d' % (b.label, b.ii, b.span, b.a))


if __name__ == '__main__':
    main()
