"""Malformed .asmbin v2 files against the GPU engines' loader, without a GPU.

usage: test_asmbin_loader.py CHECK.so ENGINE...
  CHECK.so  test_asmbin_check.asm: the header check itself, called on a buffer
            that ends at an unreadable page
  ENGINE    built engines (asm-llm-gpu, multi-arch). A damaged file must be
            refused with its own line and err=4, before the GPU is opened; a
            valid one must get as far as gpu_init (err=1xx without a GPU).
            the *-trace engines (fake GPU) must run it to the end, greedy and
            sampling.
"""
import ctypes
import mmap
import random
import re
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

VOCAB = 151672                          # smallest multiple of 4 with the Qwen3 special tokens
HT = 1 << 19
U64 = (1 << 64) - 1
F32S = {"dim": 8, "hidden": 12, "layers": 16, "heads": 20, "kv": 24, "head_dim": 28,
        "vocab": 32, "max_seq": 36, "rms_eps": 40, "theta": 44, "eos1": 48, "eos2": 52,
        "ht_mask": 56, "flags": 60, "version": 4, "magic": 0}
F64S = {"off_tok": 64, "off_embed": 72, "off_layers": 80, "stride": 88, "off_norm": 96,
        "file_size": 104, "off_lm_head": 112}
TOK = {"b2t": 0, "offsets": 8, "bytes": 16, "ht": 24}


def align64(n):
    return (n + 63) & ~63


def layer_bytes(dim, hidden, heads, kv, hd):
    n = 8 * dim + 8 * hd
    for rows, k in ((heads*hd, dim), (kv*hd, dim), (kv*hd, dim), (dim, heads*hd),
                    (hidden, dim), (hidden, dim), (dim, hidden)):
        n = align64(n) + rows * (k + k // 16)
    return align64(n)


def head(dim=128, hidden=128, layers=1, heads=1, kv=1, hd=128, vocab=VOCAB, untied=False):
    """-> header and tokenizer of a valid v2 file, and the file's size. Tokens 0..255
    are one byte each, there are no merges, and the weights that follow are zero."""
    tok = bytearray(64)
    for name, data in (("b2t", struct.pack("<256I", *range(256))),
                       ("offsets", struct.pack(f"<{vocab+1}I", *(min(i, 256) for i in range(vocab+1)))),
                       ("bytes", bytes(range(256))),
                       ("ht", struct.pack("<QII", 0, 0, 0xffffffff) * HT)):
        struct.pack_into("<Q", tok, TOK[name], len(tok))
        tok += data + bytes(-len(data) % 64)
    embed = 128 + len(tok)
    lay = align64(embed + vocab * (dim + dim // 16))
    stride = layer_bytes(dim, hidden, heads, kv, hd)
    norm = lay + layers * stride
    size = align64(norm + 4 * dim)
    off_head = size if untied else 0
    if untied:
        size = align64(size + vocab * (dim + dim // 16))
    h = struct.pack("<4s9I2f4I7Q", b"ASML", 2, dim, hidden, layers, heads, kv, hd, vocab, 64, 1e-6, 1e6,
                    151645, 151643, HT - 1, 6 if untied else 7,
                    128, embed, lay, stride, norm, size, off_head).ljust(128, b"\0")
    return h + tok, size


def model(**shape):
    data, size = head(**shape)
    return bytearray(data + bytes(size - len(data)))


def field(name, tok=128):
    if name in F32S:
        return F32S[name], "<I"
    return (F64S[name] if name in F64S else tok + TOK[name]), "<Q"


def get(b, at, fmt):
    return struct.unpack_from(fmt, b, at)[0]


def inside(b, size):
    """Independent of the engine: does everything the loader dereferences or
    uploads lie inside the file, with the shape the kernels need?"""
    h = {n: get(b, *field(n)) for n in (*F32S, *F64S)}
    dim, hd, vocab, emb = h["dim"], h["head_dim"], h["vocab"], h["off_embed"]
    if hd != 128 or not h["kv"] or h["heads"] % h["kv"] or not h["flags"] & 1 or h["layers"] > 128 \
            or vocab > 262144 or vocab % 4:
        return False
    spans = [(emb, vocab * (dim + dim // 16)), (h["off_layers"], h["layers"] * h["stride"]),
             (h["off_norm"], 4 * dim), (h["off_tok"], 64)]
    if any(o + n > size for o, n in spans) or min(h["off_layers"], h["off_norm"]) < emb:
        return False
    if h["stride"] < layer_bytes(dim, h["hidden"], h["heads"], h["kv"], hd) - 63:
        return False
    t = {n: h["off_tok"] + get(b, h["off_tok"] + o, "<Q") for n, o in TOK.items()}
    if (t["b2t"] + 1024 > size or t["ht"] + 16 * HT > size
            or t["offsets"] + 4 * (vocab + 1) > size or t["bytes"] > size):
        return False
    if max(struct.unpack_from("<256I", b, t["b2t"])) >= vocab or max(h["eos1"], h["eos2"]) >= vocab:
        return False
    offs = struct.unpack_from(f"<{vocab+1}I", b, t["offsets"])
    return all(x <= y for x, y in zip(offs, offs[1:])) and t["bytes"] + offs[-1] <= size


class Guarded:
    """A buffer with an unreadable page on each side."""
    def __init__(self, room):
        libc = ctypes.CDLL(None, use_errno=True)
        libc.mmap.restype = ctypes.c_void_p
        libc.mmap.argtypes = [ctypes.c_void_p, ctypes.c_size_t] + [ctypes.c_int] * 3 + [ctypes.c_long]
        libc.mprotect.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_int]
        self.room = (room + 4095) & ~4095
        base = libc.mmap(None, self.room + 8192, 3, mmap.MAP_PRIVATE | mmap.MAP_ANONYMOUS | mmap.MAP_NORESERVE, -1, 0)
        assert base not in (None, ctypes.c_void_p(-1).value)
        assert libc.mprotect(base, 4096, 0) == 0
        assert libc.mprotect(base + 4096 + self.room, 4096, 0) == 0
        self.end = base + 4096 + self.room

    def put(self, data, size=None):
        """data (zero-filled to size), ending at the guard page; returns its address"""
        at = self.end - (size or len(data))
        ctypes.memmove(at, bytes(data), len(data))
        return at


def edges(old, size, bits):
    top = 1 << bits
    vals = {0, 1, 2, 31, 32, 63, 64, 127, 128, 129, 255, 256, 257, size - 64, size - 1, size, size + 1,
            top // 2 - 1, top // 2, top // 2 + 1, top - 1, top - 64, top - size, top - 128, (1 << 31), (1 << 32) - 1,
            *(old + d for d in (-128, -64, -4, -1, 1, 4, 64, 128)), old * 2, top - old}
    return sorted(v % top for v in vals if v % top != old)


def check_headers(fn, shapes, fits=lambda b: True, base=None, cut=True):
    """fn(address, size) -> None if accepted, else the error line.
    fits(file): the caller's own limits, required of every accepted file.
    base: the file to damage; cut: also try it truncated."""
    base = base or model(layers=2)
    size = len(base)
    buf = Guarded(size)
    at = buf.put(base)
    view = (ctypes.c_char * size).from_address(at)
    assert fn(at, size) is None, fn(at, size)
    names = [*F32S, *F64S, *TOK]
    counts = [0, 0]

    def case(edits):
        saved = [(o, f, get(view, o, f)) for o, f, _ in edits]
        for o, f, v in edits:
            struct.pack_into(f, view, o, v)
        msg = fn(at, size)
        ok = msg is None
        assert ok or re.fullmatch(rb"error: [^\n]+\n", msg), msg
        if ok:                          # the property: accepted => all in bounds
            assert inside(view, size) and fits(view), edits
        counts[ok] += 1
        for o, f, v in reversed(saved):
            struct.pack_into(f, view, o, v)

    def edit(name, value):
        return (*field(name), value)
    for name in names:                  # every field at every edge
        o, f = field(name)
        for v in edges(get(base, o, f), size, 32 if f == "<I" else 64):
            case([edit(name, v)])
    rng = random.Random(0xA5B1)
    for _ in range(1500):               # two or three fields at once
        picked = rng.sample(names, rng.choice((2, 2, 3)))
        case([edit(n, rng.choice(edges(get(base, *field(n)), size, 32 if field(n)[1] == "<I" else 64)))
              for n in picked])
    # tables: an entry outside the vocabulary or a descending offset
    offs = 128 + get(base, 128 + TOK["offsets"], "<Q")
    for i, v in ((0, 2), (100, 0xffffffff), (VOCAB, 0), (VOCAB, 0xffffffff)):
        case([(offs + 4 * i, "<I", v)])
    b2t = 128 + get(base, 128 + TOK["b2t"], "<Q")
    case([(b2t + 4 * 97, "<I", VOCAB)])
    assert bytes(view) == bytes(base) and fn(at, size) is None
    # cut anywhere: refused, reading nothing past the cut, also when file_size agrees with it
    cuts = {*range(0, 200), size - 1, size - 64, size - 4096}
    for n in F64S:
        cuts |= {get(base, F64S[n], "<Q") + d for d in (-1, 0, 1, 63)}
    for n in TOK:
        cuts |= {128 + get(base, 128 + TOK[n], "<Q") + d for d in (-1, 0, 1)}
    cuts |= {rng.randrange(size) for _ in range(60)}
    done = 0
    for n in sorted(c for c in cuts if 0 <= c < size) if cut else ():
        part = base[:n]
        for fix in (False, True):
            if fix and n >= 112:
                struct.pack_into("<Q", part, F64S["file_size"], n)
            assert fn(buf.put(part), n) is not None, n
            done += 1
    for s in shapes:
        b = model(**s)
        g = Guarded(len(b))
        assert fn(g.put(b), len(b)) is None, s
    print(f"check: {counts[0]} damaged headers refused, {counts[1]} harmless ones accepted and in bounds, "
          f"{done} truncations refused, {len(shapes)} valid shapes accepted")


def check_so(path):
    fn = ctypes.CDLL(path).asmbin_v2_check
    fn.argtypes, fn.restype = [ctypes.c_void_p, ctypes.c_size_t], ctypes.c_char_p
    # shapes the engines run are accepted
    check_headers(fn, [dict(), dict(dim=1024, hidden=3072, heads=16, kv=8),
                       dict(dim=256, hidden=640, layers=3, heads=4, kv=2), dict(hidden=16384),
                       dict(vocab=262144)])
    # Qwen3's published shapes: the tied ones load, 8B has its own lm_head
    for name, tied, shape in (("0.6B", True, dict(dim=1024, hidden=3072, layers=28, heads=16)),
                              ("1.7B", True, dict(dim=2048, hidden=6144, layers=28, heads=16)),
                              ("4B", True, dict(dim=2560, hidden=9728, layers=36, heads=32)),
                              ("8B", False, dict(dim=4096, hidden=12288, layers=36, heads=32))):
        data, size = head(kv=8, vocab=151936, untied=not tied, **shape)
        msg = fn(Guarded(size).put(data, size), size)       # the weights are untouched zero pages
        assert msg is None if tied else msg and b"untied" in msg, (name, msg)


def run(engine, path, cwd, *args):
    return subprocess.run([str(Path(engine).resolve()), "-m", str(path), "-p", "hi", "--raw", "-n", "2", *args],
                          capture_output=True, timeout=60, cwd=cwd)


def check_engine(engine):
    base = model()
    size = len(base)
    cases = [("off_tok", 1 << 46, b"tokenizer section header lies outside the file"),
             ("off_tok", U64 - 63, b"tokenizer section header lies outside the file"),
             ("b2t", 1 << 46, b"a tokenizer table lies outside the file"),
             ("offsets", U64 - 4095, b"a tokenizer table lies outside the file"),
             ("ht", size, b"a tokenizer table lies outside the file"),
             ("off_embed", size + 4096, b"a tensor in the model header lies outside the file"),
             ("off_layers", 1 << 63, b"a tensor in the model header lies outside the file"),
             ("off_layers", 128, b"layers and final norm must follow the embedding, 64-byte aligned"),
             ("stride", 1 << 40, b"a tensor in the model header lies outside the file"),
             ("off_norm", U64 - 63, b"a tensor in the model header lies outside the file"),
             ("kv", 0, b"model header has a zero dimension"),
             ("head_dim", 1 << 20, b"dim, hidden_dim and n_heads*head_dim must be at most 16384"),
             ("vocab", 0xffffffff, b"a tensor in the model header lies outside the file"),
             ("version", 4, b"not a GGUF file or a .asmbin v2 (FP16 scales) file")]
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp) / "model.asmbin"
        for vocab in (262144, VOCAB):   # the largest vocabulary the sampler holds, and the smallest
            path.write_bytes(model(vocab=vocab))
            for args in ((), ("--temp", "0.7")):
                r = run(engine, path, tmp, *args)
                if engine.endswith("-trace"):
                    assert r.returncode == 0, (engine, vocab, args, r)
                else:                   # accepted: gpu_init is next (no GPU here)
                    code = re.search(rb"err=(\d+)", r.stderr)
                    assert r.returncode == 0 or code and int(code[1]) >= 100, (engine, vocab, args, r)

        def refused(message, *args):
            r = run(engine, path, tmp, *args)
            assert r.returncode == 1 and b"error: " + message + b"\n" in r.stderr \
                and re.search(rb"err=4 ", r.stderr), (engine, message, r)
        for name, value, message in cases:
            o, f = field(name)
            with path.open("r+b") as file:
                file.seek(o)
                file.write(struct.pack(f, value))
            refused(message)
            with path.open("r+b") as file:
                file.seek(o)
                file.write(base[o:o + struct.calcsize(f)])
        path.write_bytes(base[:120])
        refused(b"model file is shorter than the 128-byte .asmbin header")
        path.write_bytes(base[:-4096])
        refused(b"model file is shorter than its header says (truncated or incomplete copy)")
        for vocab in (262148, 700000, VOCAB + 1):   # sampling 700000 used to overrun fixed arrays
            path.write_bytes(model(vocab=vocab))
            refused(b"vocab_size must be a multiple of 4, at most 262144", "--temp", "0.7")
        path.write_bytes(model(untied=True))
        refused(b"this engine does not run .asmbin files with an untied lm_head; use the GGUF")
    print(f"{engine}: valid file accepted, {len(cases) + 6} damaged or untied files refused before gpu_init")


if __name__ == "__main__":
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    check_so(sys.argv[1])
    for e in sys.argv[2:]:
        check_engine(e)
