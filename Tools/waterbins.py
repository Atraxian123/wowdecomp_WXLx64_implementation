#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""Read and edit the water module's waterdata.bin, watertypes.bin and waterflow.bin (Python 2.6+, no packages).

Positions are game coordinates, as .gps prints them: X grows to the north, Y to the west.
Maps: 0 Eastern Kingdoms, 1 Kalimdor, 530 Outland, 571 Northrend. A file is saved as <name>.bak before its first change.

  waterbins.py presets  waterdata.bin                      write presets.json (how each water type looks)
  waterbins.py apply    waterdata.bin                      put presets.json back into waterdata.bin
  waterbins.py regions  watertypes.bin                     write regions.csv (which type is where)
  waterbins.py build    watertypes.bin                     rebuild watertypes.bin from regions.csv
  waterbins.py where    watertypes.bin MAP X Y             which type is at a position
  waterbins.py paint    watertypes.bin MAP X Y RADIUS ID   give the area that water type (ID 0 removes it)
  waterbins.py flow     waterflow.bin MAP X Y RADIUS HEADING SPEED
                        make water run toward HEADING (0 north, 90 east), SPEED 0..1 (0 = still)
"""
from __future__ import division, print_function

import csv, json, math, os, shutil, struct, sys


def finite(value):
    return not (math.isnan(value) or math.isinf(value))


def open_csv(path, mode):
    if sys.version_info[0] == 2:
        return open(path, mode + "b")
    return open(path, mode, newline="")

ORIGIN, TILE, CHUNK = 17066.666, 533.33333, 33.333333

FIELDS = [("absorption", 4), ("scatteringIntensities", 4), ("scatteringTop", 4), ("scatteringBottom", 4),
          ("depthFadeFoam", 4), ("shoreFoam", 4), ("waveFoam", 4), ("waveFoamScaling", 4), ("rapidsFoam", 4),
          ("roughness", 4)]
PRESET = "<I40f4i6i"
HEADER = "<4s13I"


def read(path):
    with open(path, "rb") as f:
        return f.read()


def save(path, data):
    if os.path.exists(path) and not os.path.exists(path + ".bak"):
        shutil.copy(path, path + ".bak")
    with open(path, "wb") as f:
        f.write(data)
    print("wrote", path)


# ---- waterdata.bin: the looks
def split_water(data):
    h = list(struct.unpack_from(HEADER, data))
    assert h[0] == b"VWD1" and h[1] == 1 and h[2] == len(data), "not a waterdata.bin"
    sections = [(h[3 + 3 * i], h[4 + 3 * i], h[5 + 3 * i]) for i in range(3)]   # offset, count, record size
    blocks = [data[o:o + n * s] for o, n, s in sections]
    return h, sections, blocks, data[h[12]:h[12] + h[13]]


def load_presets(path):
    _, sections, blocks, _ = split_water(read(path))
    out = []
    for i in range(sections[0][1]):
        v = struct.unpack_from(PRESET, blocks[0], i * sections[0][2])
        entry, at = {"id": v[0]}, 1
        for name, n in FIELDS:
            entry[name] = [float("%.9g" % x) for x in v[at:at + n]]
            at += n
        entry["tiles"], entry["masks"] = list(v[41:45]), list(v[45:51])
        out.append(entry)
    return out


def cmd_presets(path):
    out = load_presets(path)
    with open("presets.json", "w") as f:
        json.dump(out, f, indent=1)
    print("wrote presets.json:", len(out), "water types")


def cmd_apply(path):
    with open("presets.json") as f:
        apply_presets(path, json.load(f))


def apply_presets(path, presets):
    _, sections, blocks, mips = split_water(read(path))
    ntiles, nmasks = sections[1][1], sections[2][1]
    records = b""
    for p in presets:
        values = [p["id"]]
        for name, n in FIELDS:
            assert len(p[name]) == n and all(finite(x) for x in p[name]), (p["id"], name)
            values += p[name]
        assert len(p["tiles"]) == 4 and all(-1 <= t < ntiles for t in p["tiles"]), (p["id"], "tiles")
        assert len(p["masks"]) == 6 and all(-1 <= m < nmasks for m in p["masks"]), (p["id"], "masks")
        records += struct.pack(PRESET, *(values + list(p["tiles"]) + list(p["masks"])))
    assert len(set(p["id"] for p in presets)) == len(presets), "two water types share an id"
    if len(presets) > 31:
        print("warning: only the first 31 water types can be used by regions")
    blocks[0] = records
    at, table = struct.calcsize(HEADER), []
    for i, block in enumerate(blocks):
        table += [at, len(block) // sections[i][2], sections[i][2]]
        at += len(block)
    head = struct.pack(HEADER, *([b"VWD1", 1, at + len(mips)] + table + [at, len(mips)]))
    save(path, head + b"".join(blocks) + mips)


# ---- watertypes.bin: one record per 33 yard map chunk
def read_types(path):
    data = read(path)
    magic, version, size, count = struct.unpack_from("<4s3I", data)
    assert magic == b"VWT1" and version == 1 and size == len(data), "not a watertypes.bin"
    return dict(struct.unpack_from("<2I", data, 16 + 8 * i) for i in range(count))


def write_types(path, chunks):
    assert chunks, "the file needs at least one chunk"
    body = b"".join(struct.pack("<2I", k, chunks[k]) for k in sorted(chunks))
    save(path, struct.pack("<4s3I", b"VWT1", 1, 16 + len(body), len(chunks)) + body)


def key(map_id, column, row):
    return map_id << 20 | (row // 16) << 14 | (column // 16) << 8 | (row % 16 * 16 + column % 16)


def place(k):
    chunk = k & 255
    return k >> 20, (k >> 8 & 63) * 16 + chunk % 16, (k >> 14 & 63) * 16 + chunk // 16


def chunk_at(x, y):
    return int(math.floor((ORIGIN - y) / CHUNK)), int(math.floor((ORIGIN - x) / CHUNK))   # column, row


def cmd_regions(path):
    with open_csv("regions.csv", "w") as f:
        w = csv.writer(f)
        w.writerow(["map", "column", "row", "type", "centre_x", "centre_y"])
        for k, liquid in sorted(read_types(path).items()):
            m, c, r = place(k)
            w.writerow([m, c, r, liquid, round(ORIGIN - (r + .5) * CHUNK, 1), round(ORIGIN - (c + .5) * CHUNK, 1)])
    print("wrote regions.csv")


def cmd_build(path):
    with open_csv("regions.csv", "r") as f:
        write_types(path, dict((key(int(r["map"]), int(r["column"]), int(r["row"])), int(r["type"]))
                               for r in csv.DictReader(f)))


def cmd_where(path, map_id, x, y):
    c, r = chunk_at(float(x), float(y))
    print("water type:", read_types(path).get(key(int(map_id), c, r), "none (the generic lake or river)"))


def cmd_paint(path, map_id, x, y, radius, liquid):
    map_id, x, y, radius, liquid = int(map_id), float(x), float(y), float(radius), int(liquid)
    chunks, changed = read_types(path), 0
    c0, r0 = chunk_at(x, y)
    reach = int(radius / CHUNK) + 1
    for row in range(max(r0 - reach, 0), min(r0 + reach + 1, 1024)):
        for col in range(max(c0 - reach, 0), min(c0 + reach + 1, 1024)):
            cx, cy = ORIGIN - (row + .5) * CHUNK, ORIGIN - (col + .5) * CHUNK
            if math.hypot(cx - x, cy - y) > radius and (col, row) != (c0, r0):
                continue
            if liquid:
                chunks[key(map_id, col, row)] = liquid
            else:
                chunks.pop(key(map_id, col, row), None)
            changed += 1
    print(changed, "chunks")
    write_types(path, chunks)


# ---- waterflow.bin: 256x256 vectors per map tile, stored as the 16x16 blocks that move
def read_flow(path):
    data = read(path)
    magic, version, size, ntiles, nblocks, side = struct.unpack_from("<4s5I", data)
    assert magic == b"VWR1" and version == 1 and side == 16 and size == len(data), "not a waterflow.bin"
    tiles, at = [], 24 + 48 * ntiles
    for i in range(ntiles):
        m, tx, ty, _, bits = struct.unpack_from("<iiiI32s", data, 24 + 48 * i)
        bits, blocks = bytearray(bits), {}
        for b in range(256):
            if bits[b // 8] >> (b % 8) & 1:
                blocks[b] = bytearray(data[at:at + 512])
                at += 512
        tiles.append(((m, tx, ty), blocks))
    return tiles


def write_flow(path, tiles):
    records, texels, first = b"", [], 0
    for tile_key, blocks in tiles:
        bits = bytearray(32)
        for b in sorted(blocks):
            bits[b // 8] |= 1 << (b % 8)
            texels.append(bytes(blocks[b]))
        records += struct.pack("<iiiI32s", *(tile_key + (first, bytes(bits))))
        first += len(blocks)
    body = records + b"".join(texels)
    save(path, struct.pack("<4s5I", b"VWR1", 1, 24 + len(body), len(tiles), first, 16) + body)


def cmd_flow(path, map_id, x, y, radius, heading, speed):
    tiles = read_flow(path)
    print(paint_flow(tiles, int(map_id), float(x), float(y), float(radius), float(heading), float(speed)), "points")
    write_flow(path, tiles)


def paint_flow(tiles, map_id, x, y, radius, heading, speed):
    heading, speed = math.radians(heading), min(max(speed, 0.0), 1.0)
    dx, dy = math.cos(heading), -math.sin(heading)
    pair = [int(round((v * speed + 1) / 1.9921875 * 255)) for v in (dy, -dx)]
    index = dict(tiles)
    step = TILE / 255
    painted = 0
    for ty in range(int((ORIGIN - x - radius) // TILE), int((ORIGIN - x + radius) // TILE) + 1):
        for tx in range(int((ORIGIN - y - radius) // TILE), int((ORIGIN - y + radius) // TILE) + 1):
            for j in range(256):
                wx = ORIGIN - ty * TILE - j * step
                if abs(wx - x) > radius:
                    continue
                for i in range(256):
                    wy = ORIGIN - tx * TILE - i * step
                    if math.hypot(wx - x, wy - y) > radius:
                        continue
                    k = (map_id, tx, ty)
                    if k not in index:
                        if not speed:
                            continue
                        index[k] = {}
                        tiles.append((k, index[k]))
                    b = j // 16 * 16 + i // 16
                    block = index[k].setdefault(b, bytearray([128, 128] * 256))
                    o = 2 * (j % 16 * 16 + i % 16)
                    block[o:o + 2] = bytearray(pair)
                    painted += 1
    for _, blocks in tiles:
        for b in [b for b, v in blocks.items() if v == bytearray([128, 128] * 256)]:
            del blocks[b]
    return painted


if __name__ == "__main__":
    command = globals().get("cmd_" + sys.argv[1]) if len(sys.argv) > 2 else None
    if not command:
        sys.exit(__doc__)
    command(*sys.argv[2:])
