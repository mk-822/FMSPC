"""Generate small stored RAR4 fixtures from two local SPCs, no RAR writer required."""
import pathlib
import struct
import sys
import zlib


def block(kind, flags, body):
    header = struct.pack("<BHH", kind, flags, 7 + len(body)) + body
    return struct.pack("<H", zlib.crc32(header) & 65535) + header


def archive(entries):
    yield b"Rar!\x1a\x07\x00"
    yield block(0x73, 0, bytes(6))
    for name, data in entries:
        name = name.encode("ascii")
        info = struct.pack("<IIBIIBBHI", len(data), len(data), 2, zlib.crc32(data),
                           0x50210000, 20, 0x30, len(name), 32)
        yield block(0x74, 0x8000, info + name)
        yield data
    yield block(0x7b, 0, b"")


def vint(n):
    return bytes([n]) if n < 128 else bytes([128 | (n & 127)]) + vint(n >> 7)


def rar5_block(kind, flags, data):
    header = vint(kind) + vint(flags) + data
    header = vint(len(header)) + header
    return struct.pack("<I", zlib.crc32(header)) + header


def archive5(entries):
    yield b"Rar!\x1a\x07\x01\x00"
    yield rar5_block(1, 0, vint(0))
    for name, data in entries:
        name = name.encode()
        yield rar5_block(2, 2, vint(len(data)) + vint(4) + vint(len(data)) + vint(32)
                         + struct.pack("<I", zlib.crc32(data)) + vint(0) + vint(0)
                         + vint(len(name)) + name)
        yield data
    yield rar5_block(5, 0, vint(0))


if __name__ == "__main__":
    out, a, b = map(pathlib.Path, sys.argv[1:])
    out.mkdir(parents=True, exist_ok=True)
    (out / "album.RSN").write_bytes(b"".join(archive([
        ("disc/02 Theme.SPC", b.read_bytes()), ("notes.txt", b"ignored"),
        ("01 Opening.spc", a.read_bytes())])))
    (out / "empty.rsn").write_bytes(b"".join(archive([("notes.txt", b"ignored")])))
    (out / "broken.rsn").write_bytes((out / "album.RSN").read_bytes()[:200])
