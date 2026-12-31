"""Malformed MODEL.DAT files against the real m3_init (native_m3_model.asm).

usage: test_m3_model.py build/libm3_model_test.so
"""
import ctypes
import signal
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "kernels/sm86/dense"))
from test_asmbin_loader import HT, U64, Guarded, check_headers, field, get, model  # noqa: E402

lib = ctypes.CDLL(sys.argv[1])
fn = lib.m3_model_test
fn.argtypes = [ctypes.c_void_p, ctypes.c_uint64, ctypes.POINTER(ctypes.c_char_p)]


def m3(at, size):
    line = ctypes.c_char_p()
    if fn(at, size, ctypes.byref(line)):
        return None
    return line.value


def fits(b):
    """what the kernels in sass_decode_sm86.inc and the 160 QMD slots take"""
    dim, hidden, layers, heads = (get(b, *field(n)) for n in ("dim", "hidden", "layers", "heads"))
    return dim == 1024 and hidden % 1024 == 0 and heads % 8 == 0 and 5 * layers + 5 <= 160


def shape(**kw):
    return dict(dict(dim=1024, hidden=1024, heads=8, kv=1), **kw)


def load(b):
    return m3(Guarded(len(b)).put(b), len(b))


# Truncations are the shared check's (test_asmbin_loader.py); these files are large.
check_headers(m3, [shape(layers=31), shape(vocab=262144), dict(dim=1024, hidden=3072, heads=16, kv=8, layers=28, vocab=151936)],
              fits, model(**shape(layers=2)), cut=False)
WIDTH = b"error: M3 runs dim 1024 with hidden_dim and n_heads*128 multiples of 1024\n"
for bad, line in ((shape(layers=32), b"error: more than 31 layers do not fit the M3 QMD slots\n"),
                  (dict(), WIDTH), (dict(dim=2048, hidden=6144, heads=16, kv=8), WIDTH),
                  (dict(dim=1024, hidden=3072, heads=4, kv=2), WIDTH), (shape(hidden=3200), WIDTH),
                  (shape(vocab=262148), b"error: vocab_size must be a multiple of 4, at most 262144\n")):
    got = load(model(**bad))
    assert got == line, (bad, got)
print("m3_init: 6 shapes its kernels cannot run refused")

# a merge table without an empty slot must not hang the prompt encoder
b = model(**shape())
table = 128 + get(b, *field("ht"))
b[table:table + 16 * HT] = struct.pack("<QII", U64, 0, 1) * HT
at = Guarded(len(b)).put(b)
assert m3(at, len(b)) is None
out = (ctypes.c_uint32 * 2)()
signal.alarm(10)                        # the default action ends the process
assert lib.m3_encode_test(b"hi", 2, out, ctypes.c_uint64(2)) == 2 and list(out) == [*b"hi"]
signal.alarm(0)
print("m3_tok_encode_bpe: full merge table handled")
