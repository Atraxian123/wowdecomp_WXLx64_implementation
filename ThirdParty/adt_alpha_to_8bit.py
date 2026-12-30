#!/usr/bin/env python3
"""Converts the 4-bit (2048 byte) alpha maps of 3.3.5 ADTs to 8-bit (4096 byte), for maps whose WDT has MPHD flag 0x4.
Usage: python adt_alpha_to_8bit.py out_folder tile1.adt [tile2.adt ...]   (originals are not touched)"""
import os, struct, sys

u32 = lambda b, o: struct.unpack_from("<I", b, o)[0]
put = lambda b, o, v: struct.pack_into("<I", b, o, v)

def expand(src, fix_edges):
    out = bytearray(4096)
    for i, byte in enumerate(src):
        out[2 * i], out[2 * i + 1] = (byte & 15) * 17, (byte >> 4) * 17
    if fix_edges:  # only 63x63 of the data is valid: repeat the last column and row
        for y in range(64):
            out[y * 64 + 63] = out[y * 64 + 62]
        out[63 * 64:] = out[62 * 64:63 * 64]
    return out

def convert_chunk(c):
    """c = one whole MCNK chunk; returns it rebuilt, or unchanged if there is nothing to convert"""
    flags, layers = u32(c, 8), u32(c, 8 + 0x0C)
    mcly, mcal = u32(c, 8 + 0x1C), u32(c, 8 + 0x24)
    if not mcal or not mcly:
        return c
    assert c[mcly:mcly + 4] == b"YLCM" and c[mcal:mcal + 4] == b"LACM", "unexpected chunk layout"
    old_size = u32(c, 8 + 0x28) - 8
    old = bytes(c[mcal + 8:mcal + 8 + old_size])
    used = [e for e in (mcly + 8 + 16 * i for i in range(layers)) if u32(c, e + 4) & 0x100]
    if not used:
        return c
    offsets = [u32(c, e + 8) for e in used]
    ends = offsets[1:] + [old_size]
    if any(u32(c, e + 4) & 0x200 for e in used) or any(b - a != 2048 for a, b in zip(offsets, ends)):
        if all(b - a == 4096 for a, b in zip(offsets, ends)) or all(u32(c, e + 4) & 0x200 for e in used):
            return c  # already 8-bit
        raise ValueError("mixed or unknown alpha layout")
    c = bytearray(c)
    new = bytearray()
    for e, start in zip(used, offsets):
        put(c, e + 8, len(new))
        new += expand(old[start:start + 2048], not flags & 0x8000)
    grow = len(new) - old_size
    for field in (0x14, 0x18, 0x1C, 0x20, 0x2C, 0x58, 0x60, 0x74, 0x78):  # offsets to sub-chunks after MCAL move
        if u32(c, 8 + field) > mcal:
            put(c, 8 + field, u32(c, 8 + field) + grow)
    put(c, 8 + 0x28, len(new) + 8)
    put(c, mcal + 4, len(new))
    c[mcal + 8:mcal + 8 + old_size] = new
    put(c, 4, len(c) - 8)
    return c

def convert(data):
    out, moved, at = bytearray(), {}, 0
    while at + 8 <= len(data):
        size = u32(data, at + 4)
        chunk = data[at:at + 8 + size]
        moved[at] = len(out)
        if chunk[:4] == b"KNCM":
            chunk = convert_chunk(chunk)
        out += chunk
        at += 8 + size
    out += data[at:]
    mhdr = data.index(b"RDHM") + 8
    base_old, base_new = mhdr, moved[mhdr - 8] + 8
    for i in range(1, 12):  # MHDR offsets, relative to the MHDR data
        rel = u32(data, mhdr + 4 * i)
        if rel:
            put(out, base_new + 4 * i, moved[base_old + rel] - base_new)
    mcin = base_new + u32(out, base_new + 4) + 8
    for i in range(256):
        old = u32(data, data.index(b"NICM") + 8 + 16 * i)
        if old:
            new = moved[old]
            put(out, mcin + 16 * i, new)
            put(out, mcin + 16 * i + 4, u32(out, new + 4) + 8)
    return bytes(out)

if __name__ == "__main__":
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    os.makedirs(sys.argv[1], exist_ok=True)
    for path in sys.argv[2:]:
        target = os.path.join(sys.argv[1], os.path.basename(path))
        if os.path.abspath(target) == os.path.abspath(path):
            sys.exit("choose a different output folder")
        try:
            with open(path, "rb") as f:
                data = f.read()
            result = convert(data)
            with open(target, "wb") as f:
                f.write(result)
            print(path, "->", target, "converted" if result != data else "unchanged")
        except Exception as error:
            print(path, "SKIPPED:", error)
