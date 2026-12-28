#!/usr/bin/env python3
"""
tools/gen_world_graph.py -- Generate sdk/world_graph_data.inc from extracted
Pokemon Black/White ROM data (a/0/1/2, a/0/0/9, a/1/2/5, and optionally a/0/0/2
for human-readable zone name comments).

Discovers:
  1. All 5 major Unova bridges:
     - Driftveil Drawbridge (96 <-> 253 <-> 329, WP_FLAG_BRIDGE | WP_FLAG_ENABLED)
     - Marvelous Bridge     (383 <-> 384 <-> 263 <-> 380 <-> 378, WP_FLAG_BRIDGE)
     - Tubeline Bridge      (345 <-> 347 <-> 254 <-> 349 <-> 348, WP_FLAG_BRIDGE)
     - Village Bridge       (365 <-> 366 <-> 255 <-> 369 <-> 368, WP_FLAG_BRIDGE | WP_FLAG_HYBRID)
     - Skyarrow Bridge      (155 <-> 250 <-> 251 <-> 249 <-> 252 <-> 28, WP_FLAG_BRIDGE | WP_FLAG_RAIL)
  2. All Route <-> City Gatehouses in Unova (mapType == 16 zones with >= 2
     distinct Matrix 0 outdoor ConnectData exits, WP_FLAG_GATE).

Uses Python 3 stdlib only.
"""

import argparse
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_DATA_ROOT = os.path.normpath(
    os.path.join(HERE, '..', '..', 'aletheia', 'extract', 'data')
)
DEFAULT_OUT_PATH = os.path.normpath(
    os.path.join(HERE, '..', 'sdk', 'world_graph_data.inc')
)

OPPOSITE_DIR = {1: 2, 2: 1, 3: 4, 4: 3}
DIR_NAME = {0: 'NONE', 1: 'N', 2: 'S', 3: 'E', 4: 'W'}

BRIDGES = [
    (
        'Driftveil Drawbridge',
        [96, 253, 329],
        'WP_FLAG_BRIDGE | WP_FLAG_ENABLED',
    ),
    (
        'Marvelous Bridge',
        [383, 384, 263, 380, 378],
        'WP_FLAG_BRIDGE',
    ),
    (
        'Tubeline Bridge',
        [345, 347, 254, 349, 348],
        'WP_FLAG_BRIDGE',
    ),
    (
        'Village Bridge',
        [365, 366, 255, 369, 368],
        'WP_FLAG_BRIDGE | WP_FLAG_HYBRID',
    ),
    (
        'Skyarrow Bridge',
        [155, 250, 251, 249, 252, 28],
        'WP_FLAG_BRIDGE | WP_FLAG_RAIL',
    ),
]


def read_narc(path):
    with open(path, 'rb') as f:
        d = f.read()
    off, fat, img = 16, None, None
    while off < len(d):
        mg = d[off:off + 4]
        sz = struct.unpack_from('<I', d, off + 4)[0]
        if mg == b'BTAF':
            n = struct.unpack_from('<I', d, off + 8)[0]
            fat = [
                struct.unpack_from('<II', d, off + 12 + 8 * i)
                for i in range(n)
            ]
        elif mg == b'GMIF':
            img = off + 8
        off += sz
    if fat is None or img is None:
        raise ValueError(f'Invalid NARC file: {path}')
    return [d[img + a:img + b] for a, b in fat]


def decode_msg_bank(member):
    ne = struct.unpack_from('<H', member, 2)[0]
    bo = struct.unpack_from('<I', member, 12)[0]
    out = []
    for k in range(ne):
        o, n, _ = struct.unpack_from('<IHH', member, bo + 4 + 8 * k)
        key = (0x7C89 + 0x2983 * k) & 0xFFFF
        chars = []
        for j in range(n):
            c = struct.unpack_from('<H', member, bo + o + 2 * j)[0] ^ key
            key = ((key << 3) | (key >> 13)) & 0xFFFF
            if c == 0xFFFF:
                break
            if 32 <= c < 127:
                chars.append(chr(c))
        out.append(''.join(chars))
    return out


class RomData:
    def __init__(self, data_root):
        a = os.path.join(data_root, 'a')
        self.zh = read_narc(os.path.join(a, '0', '1', '2'))[0]
        self.matrices = read_narc(os.path.join(a, '0', '0', '9'))
        self.events = read_narc(os.path.join(a, '1', '2', '5'))
        self.nzones = len(self.zh) // 48

        self.places = []
        msg_path = os.path.join(a, '0', '0', '2')
        if os.path.isfile(msg_path):
            msgs = read_narc(msg_path)
            if len(msgs) > 89:
                self.places = decode_msg_bank(msgs[89])

    def zone(self, z):
        h = self.zh[z * 48:(z + 1) * 48]
        place_id = struct.unpack_from('<H', h, 0x1A)[0] & 0x3FF
        name = (
            self.places[place_id]
            if place_id < len(self.places) and self.places[place_id]
            else f'Zone {z}'
        )
        return {
            'id': z,
            'map_type': h[0],
            'matrix': struct.unpack_from('<H', h, 4)[0],
            'event': struct.unpack_from('<H', h, 0x16)[0],
            'name': name,
        }

    def matrix_size(self, matrix_id):
        if matrix_id >= len(self.matrices):
            return (0, 0)
        m = self.matrices[matrix_id]
        if len(m) < 8:
            return (0, 0)
        w, h = struct.unpack_from('<HH', m, 4)
        return (w, h)

    def connects(self, z):
        ev_id = self.zone(z)['event']
        if ev_id >= len(self.events):
            return []
        ev = self.events[ev_id]
        if len(ev) < 8:
            return []
        nbg, nnpc, ncon, _npos = ev[4:8]
        off = 8 + nbg * 0x14 + nnpc * 0x24
        out = []
        for i in range(ncon):
            r = off + i * 0x14
            if r + 0x14 > len(ev):
                break
            dst_zone, exit_id, exit_dir, exit_type, pos_type = (
                struct.unpack_from('<HHBBH', ev, r)
            )
            if pos_type == 0:
                x, y, zz, sx, sz = struct.unpack_from('<hhhHH', ev, r + 8)
                out.append({
                    'idx': i,
                    'dst_zone': dst_zone,
                    'exit_id': exit_id,
                    'dir': exit_dir,
                    'type': exit_type,
                    'pos_type': 0,
                    'x': x,
                    'y': y,
                    'z': zz,
                    'sx': max(sx, 1),
                    'sz': max(sz, 1),
                })
            else:
                rail, lgrid, wgrid, lsize, wsize, flip = (
                    struct.unpack_from('<HHhHHH', ev, r + 8)
                )
                out.append({
                    'idx': i,
                    'dst_zone': dst_zone,
                    'exit_id': exit_id,
                    'dir': exit_dir,
                    'type': exit_type,
                    'pos_type': 1,
                    'rail': rail,
                    'lgrid': lgrid,
                    'wgrid': wgrid,
                    'lsize': lsize,
                    'wsize': wsize,
                    'flip': flip,
                })
        return out


def compute_clip(c):
    """Return (clip_axis_enum_name, clip_val) for a grid ConnectData record."""
    if c['pos_type'] != 0:
        return ('WP_CLIP_NONE', 0.0)
    x = float(c['x'])
    z = float(c['z'])
    sx = c['sx']
    sz = c['sz']
    d = c['dir']
    if d == 3:    # East (+X): clip fake backdrop beyond east edge of trigger
        return ('WP_CLIP_MAX_X', x + (sx - 1) * 16.0 + 8.0)
    elif d == 4:  # West (-X): clip fake backdrop beyond west edge of trigger
        return ('WP_CLIP_MIN_X', x - 8.0)
    elif d == 2:  # South (+Z): clip fake backdrop beyond south edge of trigger
        return ('WP_CLIP_MAX_Z', z + (sz - 1) * 16.0 + 8.0)
    elif d == 1:  # North (-Z): clip fake backdrop beyond north edge of trigger
        return ('WP_CLIP_MIN_Z', z - 8.0)
    return ('WP_CLIP_NONE', 0.0)


def compute_grid_offset(src, dst):
    """
    Compute (offset_x, offset_y, offset_z) in map units such that:
        dst_in_src_space = dst_local + offset
    When src and dst are opposite cardinal directions, walking 1 tile past src
    trigger center lands seamlessly on dst trigger center, and
        offset(A -> B) == -offset(B -> A)
    holds identically.
    """
    if src['pos_type'] != 0 or dst['pos_type'] != 0:
        return (0.0, 0.0, 0.0)

    src_cx = float(src['x']) + (src['sx'] - 1) * 8.0
    src_cy = float(src['y'])
    src_cz = float(src['z']) + (src['sz'] - 1) * 8.0

    dst_cx = float(dst['x']) + (dst['sx'] - 1) * 8.0
    dst_cy = float(dst['y'])
    dst_cz = float(dst['z']) + (dst['sz'] - 1) * 8.0

    step_x = 0.0
    step_z = 0.0
    if OPPOSITE_DIR.get(src['dir']) == dst['dir']:
        if src['dir'] == 3:    # East (+X)
            step_x = (src['sx'] + dst['sx']) * 8.0
        elif src['dir'] == 4:  # West (-X)
            step_x = -(src['sx'] + dst['sx']) * 8.0
        elif src['dir'] == 2:  # South (+Z)
            step_z = (src['sz'] + dst['sz']) * 8.0
        elif src['dir'] == 1:  # North (-Z)
            step_z = -(src['sz'] + dst['sz']) * 8.0

    return (
        src_cx + step_x - dst_cx,
        src_cy - dst_cy,
        src_cz + step_z - dst_cz,
    )


def make_portal(pid, rom, src_z, src_c, dst_z, dst_c, flags_expr, group_label):
    sz = rom.zone(src_z)
    dz = rom.zone(dst_z)
    src_clip_axis, src_clip_val = compute_clip(src_c)
    dst_clip_axis, dst_clip_val = compute_clip(dst_c)
    ox, oy, oz = compute_grid_offset(src_c, dst_c)

    if src_c['pos_type'] == 0:
        src_tx = src_c['x'] // 16
        src_tz = src_c['z'] // 16
        src_sx = src_c['sx']
        src_sz = src_c['sz']
    else:
        src_tx, src_tz, src_sx, src_sz = 0, 0, 1, 1

    if dst_c['pos_type'] == 0:
        dst_tx = dst_c['x'] // 16
        dst_tz = dst_c['z'] // 16
        dst_sx = dst_c['sx']
        dst_sz = dst_c['sz']
    else:
        dst_tx, dst_tz, dst_sx, dst_sz = 0, 0, 1, 1

    return {
        'id': pid,
        'group': group_label,
        'src_zone': src_z,
        'src_name': sz['name'],
        'src_matrix': sz['matrix'],
        'src_connect_id': src_c['idx'],
        'src_tile_x': src_tx,
        'src_tile_z': src_tz,
        'src_size_x': src_sx,
        'src_size_z': src_sz,
        'src_dir': src_c['dir'],
        'dst_dir': dst_c['dir'],
        'dst_zone': dst_z,
        'dst_name': dz['name'],
        'dst_matrix': dz['matrix'],
        'dst_connect_id': dst_c['idx'],
        'dst_tile_x': dst_tx,
        'dst_tile_z': dst_tz,
        'dst_size_x': dst_sx,
        'dst_size_z': dst_sz,
        'src_clip_axis': src_clip_axis,
        'dst_clip_axis': dst_clip_axis,
        'src_clip_val': src_clip_val,
        'dst_clip_val': dst_clip_val,
        'offset_x': ox,
        'offset_y': oy,
        'offset_z': oz,
        'flags': flags_expr,
        'story_work_id': 0,
        'story_work_min': 0,
    }


def find_mutual_connects(rom, a, b):
    ca = rom.connects(a)
    cb = rom.connects(b)
    pairs = []
    for c in ca:
        if c['dst_zone'] != b:
            continue
        eid = c['exit_id']
        if eid < len(cb):
            rev = cb[eid]
            if rev['dst_zone'] == a and rev['exit_id'] == c['idx']:
                pairs.append((c, rev))
    return pairs


def discover_portals(rom):
    portals = []
    seen_edges = set()
    next_id = 1

    def add_pair(a, ca, b, cb, flags_expr, group_label):
        nonlocal next_id
        key_ab = (a, ca['idx'], b, cb['idx'])
        key_ba = (b, cb['idx'], a, ca['idx'])
        if key_ab in seen_edges or key_ba in seen_edges:
            return
        seen_edges.add(key_ab)
        seen_edges.add(key_ba)
        portals.append(
            make_portal(next_id, rom, a, ca, b, cb, flags_expr, group_label)
        )
        next_id += 1
        portals.append(
            make_portal(next_id, rom, b, cb, a, ca, flags_expr, group_label)
        )
        next_id += 1

    # 1. All 5 major Unova bridges
    bridge_count = 0
    for bname, chain, flags_expr in BRIDGES:
        for a, b in zip(chain, chain[1:]):
            pairs = find_mutual_connects(rom, a, b)
            if not pairs:
                raise RuntimeError(
                    f'No mutual ConnectData pair found for {bname} link {a} <-> {b}'
                )
            for ca, cb in pairs:
                before = len(portals)
                add_pair(a, ca, b, cb, flags_expr, f'Bridge: {bname}')
                bridge_count += len(portals) - before

    # 2. All Route <-> City Gatehouses (mapType == 16 with >= 2 distinct Matrix 0 outdoor exits)
    gate_count = 0
    for z in range(rom.nzones):
        zi = rom.zone(z)
        if zi['map_type'] != 16:
            continue
        conns = rom.connects(z)
        m0_exits = [
            c for c in conns
            if c['dst_zone'] < rom.nzones
            and rom.zone(c['dst_zone'])['matrix'] == 0
            and c['pos_type'] == 0
        ]
        distinct_m0 = sorted({c['dst_zone'] for c in m0_exits})
        if len(distinct_m0) < 2:
            continue
        for c in m0_exits:
            dst = c['dst_zone']
            dst_conns = rom.connects(dst)
            if c['exit_id'] >= len(dst_conns):
                continue
            rev = dst_conns[c['exit_id']]
            if rev['dst_zone'] != z or rev['exit_id'] != c['idx'] or rev['pos_type'] != 0:
                continue
            before = len(portals)
            add_pair(z, c, dst, rev, 'WP_FLAG_GATE', f'Gate: Zone {z} ({zi["name"]})')
            gate_count += len(portals) - before

    return portals, bridge_count, gate_count


def format_float(v):
    if v == 0.0:
        return '0.0f'
    return f'{v:.1f}f'


def emit_inc(portals, out_path):
    lines = [
        '/* Auto-generated by tools/gen_world_graph.py -- DO NOT EDIT BY HAND. */',
        '',
    ]
    current_group = None
    for p in portals:
        if p['group'] != current_group:
            if current_group is not None:
                lines.append('')
            current_group = p['group']
            lines.append(f'/* === {current_group} === */')

        src_d = DIR_NAME.get(p['src_dir'], str(p['src_dir']))
        dst_d = DIR_NAME.get(p['dst_dir'], str(p['dst_dir']))
        lines.append(
            f'/* [{p["id"]}] Z{p["src_zone"]} ({p["src_name"]}, M{p["src_matrix"]})'
            f'[{p["src_connect_id"]}] ({src_d}) -> '
            f'Z{p["dst_zone"]} ({p["dst_name"]}, M{p["dst_matrix"]})'
            f'[{p["dst_connect_id"]}] ({dst_d}) | '
            f'off=({p["offset_x"]:.1f}, {p["offset_y"]:.1f}, {p["offset_z"]:.1f}) | '
            f'clip=({p["src_clip_axis"]}:{p["src_clip_val"]:.1f}, '
            f'{p["dst_clip_axis"]}:{p["dst_clip_val"]:.1f}) */'
        )
        lines.append(
            '    { '
            f'{p["id"]}, {p["src_zone"]}, {p["src_matrix"]}, {p["src_connect_id"]}, '
            f'{p["src_tile_x"]}, {p["src_tile_z"]}, '
            f'{p["src_size_x"]}, {p["src_size_z"]}, '
            f'{p["src_dir"]}, {p["dst_dir"]}, '
            f'{p["dst_zone"]}, {p["dst_matrix"]}, {p["dst_connect_id"]}, '
            f'{p["dst_tile_x"]}, {p["dst_tile_z"]}, '
            f'{p["dst_size_x"]}, {p["dst_size_z"]}, '
            f'{p["src_clip_axis"]}, {p["dst_clip_axis"]}, '
            f'{format_float(p["src_clip_val"])}, {format_float(p["dst_clip_val"])}, '
            f'{format_float(p["offset_x"])}, {format_float(p["offset_y"])}, {format_float(p["offset_z"])}, '
            f'{p["flags"]}, {p["story_work_id"]}, {p["story_work_min"]}'
            ' },'
        )

    lines.append('')
    os.makedirs(os.path.dirname(os.path.abspath(out_path)), exist_ok=True)
    with open(out_path, 'w', encoding='utf-8') as f:
        f.write('\n'.join(lines))


def verify_symmetry(portals):
    by_key = {
        (p['src_zone'], p['src_connect_id'], p['dst_zone'], p['dst_connect_id']): p
        for p in portals
    }
    for p in portals:
        rev_key = (p['dst_zone'], p['dst_connect_id'], p['src_zone'], p['src_connect_id'])
        if rev_key not in by_key:
            raise AssertionError(f'Missing reverse portal for {p["id"]}')
        rev = by_key[rev_key]
        if (
            abs(p['offset_x'] + rev['offset_x']) > 1e-5
            or abs(p['offset_y'] + rev['offset_y']) > 1e-5
            or abs(p['offset_z'] + rev['offset_z']) > 1e-5
        ):
            raise AssertionError(
                f'Asymmetric offset between portal {p["id"]} and {rev["id"]}: '
                f'({p["offset_x"]}, {p["offset_y"]}, {p["offset_z"]}) vs '
                f'({rev["offset_x"]}, {rev["offset_y"]}, {rev["offset_z"]})'
            )


def main():
    ap = argparse.ArgumentParser(description='Generate sdk/world_graph_data.inc')
    ap.add_argument('--data', default=DEFAULT_DATA_ROOT, help='Extracted ROM data root')
    ap.add_argument('--out', default=DEFAULT_OUT_PATH, help='Output .inc path')
    args = ap.parse_args()

    rom = RomData(args.data)
    portals, bridge_count, gate_count = discover_portals(rom)
    verify_symmetry(portals)
    emit_inc(portals, args.out)

    print(
        f'Generated {args.out}: {len(portals)} portals '
        f'({bridge_count} bridge + {gate_count} gate, all symmetric).'
    )


if __name__ == '__main__':
    main()
