"""Malformed PLE sidecar GGUFs against gg_parse_ple_mem.

usage: test_ple_guard.py build/ple-guard build/qwen35

ple_guard.asm places each file against an unreadable page, so any read past the
end kills it. An accepted table must be the one an independent bounded parser
finds. Then the shipped binary must refuse a damaged --ple-gguf file.
"""
import random
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

WIDTH = {0: 1, 1: 1, 2: 2, 3: 2, 4: 4, 5: 4, 6: 4, 7: 1, 10: 8, 11: 8, 12: 8}
BLOCK = {20: (32, 18), 30: (1, 2)}      # the two types gg_parse_ple_mem loads
SYNTH = Path(__file__).resolve().parents[4] / "tools/trace/synth_gguf.py"
NAME = b"per_layer_token_embd.weight"
U32, U64 = (1 << 32) - 1, (1 << 64) - 1


def ple(ndim=2, align=64, kind=20, extra=True):
    """-> file, [(offset, format) of every length, count, type and size field]"""
    b, at = bytearray(), []

    def num(fmt, v):
        at.append((len(b), fmt))
        b.extend(struct.pack(fmt, v))

    def text(s):
        num("<Q", len(s))
        b.extend(s)
    b += b"GGUF"
    num("<I", 3)
    num("<Q", 2)
    num("<Q", 4 if extra else 1)
    text(b"general.alignment")
    num("<I", 4)
    num("<I", align)
    if extra:
        text(b"x.names")
        num("<I", 9)
        num("<I", 8)
        num("<Q", 2)
        text(b"one")
        text(b"three")
        text(b"x.ids")
        num("<I", 9)
        num("<I", 5)
        num("<Q", 3)
        b += bytes(12)
        text(b"general.name")
        num("<I", 8)
        text(b"ple")
    text(b"other.weight")
    num("<I", 1)
    num("<Q", 32)
    num("<I", 0)
    num("<Q", 0)
    text(NAME)
    num("<I", ndim)
    for d in (128, 10, 1, 1)[:ndim]:
        num("<Q", d)
    num("<I", kind)
    num("<Q", 128)
    b += bytes(-len(b) % align + 128 + 10 * 256)
    return b, at


def parse(b):
    """the table (offset, rows, row bytes), or None"""
    p = 0

    def take(n):
        nonlocal p
        if n > len(b) - p:
            raise ValueError
        p += n
        return bytes(b[p - n:p])

    def num(fmt):
        return struct.unpack(fmt, take(struct.calcsize(fmt)))[0]
    try:
        if take(4) != b"GGUF" or num("<I") != 3:
            return None
        tensors, metas, align = num("<Q"), num("<Q"), 32
        for _ in range(metas):
            key, kind, count = take(num("<Q")), num("<I"), 1
            tag = kind
            if kind == 9:
                kind, count = num("<I"), num("<Q")
            if kind == 8:
                for _ in range(count):
                    take(num("<Q"))
            elif kind in WIDTH:
                value = take(WIDTH[kind] * count)
                if key == b"general.alignment":
                    if tag != 4:
                        return None
                    align = struct.unpack("<I", value)[0]
            else:
                return None
        found = None
        for _ in range(tensors):
            name, ndim = take(num("<Q")), num("<I")
            if not 1 <= ndim <= 4:
                return None
            dims = [num("<Q") for _ in range(ndim)] + [1]
            kind, off = num("<I"), num("<Q")
            if name == NAME:
                found = dims[0], dims[1], kind, off
        if not found or not align or align & align - 1:
            return None
        k, rows, kind, off = found
        if kind not in BLOCK or k != 128:
            return None
        row = k // BLOCK[kind][0] * BLOCK[kind][1]
        base = -(-p // align) * align + off
        return (base, rows, row) if base + rows * row <= len(b) else None
    except ValueError:
        return None


def check_engine(engine):
    with tempfile.TemporaryDirectory() as tmp:
        main_gguf, side = Path(tmp) / "main.gguf", Path(tmp) / "ple.gguf"
        subprocess.run([sys.executable, "-B", SYNTH, "qwen35-0.8b", main_gguf, "--layers", "4"],
                       check=True, capture_output=True)

        def run(data):
            side.write_bytes(data)
            return subprocess.run([engine, "-m", main_gguf, "--ple-gguf", side, "--inspect"],
                                  capture_output=True, timeout=30)
        good, at = ple()
        r = run(good)
        assert r.returncode == 0 and b"nvalid" not in r.stdout + r.stderr, r
        bad = {"key length": (24, "<Q", 1 << 46), "value type": (at[4][0], "<I", 1 << 30),
               "alignment 0": (at[5][0], "<I", 0), "ndim 0": (at[-5][0], "<I", 0),
               "tensor name length": (at[-6][0], "<Q", U64 - 7)}
        for what, (o, fmt, v) in bad.items():
            data = bytearray(good)
            struct.pack_into(fmt, data, o, v)
            r = run(data)
            assert r.returncode == 1 and b"Invalid or unsupported GGUF" in r.stdout + r.stderr, (what, r)
        print(f"{engine}: valid PLE file accepted, {len(bad)} damaged ones refused")


def main(probe, engine):
    rng = random.Random(0x91E)
    files = []
    for args in ({}, dict(ndim=1), dict(ndim=4), dict(align=32, kind=30), dict(extra=False)):
        b, at = ple(**args)
        files.append(b)
        files += [b[:n] for n in range(at[-1][0] + 72)] + [b[:-n] for n in (1, 64, 128, 1300)]

        def edited(picks):
            c = bytearray(b)
            for o, fmt in picks:
                old, top = struct.unpack_from(fmt, b, o)[0], (U32 if fmt == "<I" else U64)
                v = rng.choice(edges(old, len(b), top)) if len(picks) > 1 else picks[(o, fmt)]
                struct.pack_into(fmt, c, o, v)
            return c

        def edges(old, size, top):
            return [v & top for v in (0, 1, 2, 3, 5, 8, 9, 12, 13, 255, 256, old - 1, old + 1, old * 2, size - 1, size,
                                      size + 1, 1 << 31, 1 << 32, 1 << 61, 1 << 62, 1 << 63, top - 7, top - 63, top)]
        for o, fmt in at:
            old, top = struct.unpack_from(fmt, b, o)[0], (U32 if fmt == "<I" else U64)
            files += [edited({(o, fmt): v}) for v in edges(old, len(b), top)]
        files += [edited(dict.fromkeys(rng.sample(at, 2))) for _ in range(300)]
    data = b"".join(struct.pack("<I", len(f)) + f for f in files)
    r = subprocess.run([probe], input=data, capture_output=True, timeout=60)
    assert r.returncode == 0, f"probe died with {r.returncode} after {len(r.stdout)} bytes of results"
    p = accepted = 0
    for i, f in enumerate(files):
        got = None
        if r.stdout[p:p + 1] == b"A":
            got, accepted = struct.unpack_from("<3Q", r.stdout, p + 1), accepted + 1
            p += 24
        p += 1
        want = parse(f)
        assert got == want, (i, got, want, bytes(f[:400]))
    assert p == len(r.stdout)
    print(f"ple: {len(files)} files, {accepted} accepted with the table the reference finds, the rest refused")
    check_engine(engine)


if __name__ == "__main__":
    main(*sys.argv[1:])
