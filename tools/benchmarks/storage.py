"""Local FULL-sync SQLite and immutable pack tuning. Use a disposable SSD directory."""
import argparse
import ctypes
import hashlib
import json
import mmap
import os
from pathlib import Path
import random
import sqlite3
import statistics
import tempfile
import time


def measure(action, repeat=5):
    timings = []
    for _ in range(repeat):
        start = time.perf_counter_ns()
        action()
        timings.append((time.perf_counter_ns() - start) / 1e6)
    return round(statistics.median(timings), 3)


def catalog(root, journal, threshold, page, samples):
    path = root / f"{journal}-{page}-{threshold}.db"
    db = sqlite3.connect(path)
    db.execute(f"pragma page_size={page}")
    assert db.execute(f"pragma journal_mode={journal}").fetchone()[0] == journal
    db.execute("pragma synchronous=FULL")
    db.executescript("create table asset(id integer primary key, name text, revision integer, digest blob);"
                     "create table object(digest blob primary key, data blob, offset integer);")
    rows = [(i, f"Material{i}", 1, hashlib.sha256(data).digest()) for i, data in enumerate(samples)]
    start = time.perf_counter()
    offset = 0
    with db, path.with_suffix(".pack").open("xb") as pack:
        for (_, _, _, key), data in zip(rows, samples):
            inline = len(data) <= threshold
            db.execute("insert into object values(?,?,?)", (key, data if inline else None, offset))
            if not inline:
                pack.write(data)
                offset += len(data)
        pack.flush()
        os.fsync(pack.fileno())
        db.executemany("insert into asset values(?,?,?,?)", rows)
    initial = round((time.perf_counter() - start) * 1000, 2)

    def update():
        with db:
            db.execute("update asset set revision=revision+1 where id=1000")

    def save_small():
        data = os.urandom(768)
        key = hashlib.sha256(data).digest()
        inline = len(data) <= threshold
        if not inline:
            with (root / (key.hex()+".pack")).open("xb") as file:
                file.write(data)
                file.flush()
                os.fsync(file.fileno())
        with db:
            db.execute("insert into object values(?,?,0)", (key, data if inline else None))
            db.execute("update asset set revision=revision+1,digest=? where id=1000", (key,))

    with path.with_suffix(".pack").open("rb") as pack:
        def lookup():
            for i in range(0, len(rows), 17):
                data, pos = db.execute("select data,offset from object where digest=?", (rows[i][3],)).fetchone()
                if data is None:
                    pack.seek(pos)
                    data = pack.read(len(samples[i]))
                assert data == samples[i]
        result = dict(journal=journal, page=page, inline=threshold, create_ms=initial,
                      scan_ms=measure(lambda: list(db.execute("select * from asset"))),
                      edit_ms=measure(update, 31), read_ms=measure(lookup), small_ms=measure(save_small, 11))
    db.close()
    return result


def pack_io(root, data, size):
    paths = []
    start = time.perf_counter()
    for pos in range(0, len(data), size):
        path = root / f"{size}-{pos}.pack"
        paths.append(path)
        with path.open("xb") as file:
            file.write(memoryview(data)[pos:pos+size])
            file.flush()
            os.fsync(file.fileno())
    write = round((time.perf_counter() - start) * 1000, 2)
    offsets = random.Random(42).sample(range(0, len(data)-65536, 65536), 512)
    files = [p.open("rb") for p in paths]
    maps = [mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) for f in files]

    def read(strategy):
        for pos in offsets:
            index, offset = divmod(pos, size)
            if strategy == "mapped":
                block = maps[index][offset:offset+65536]
            else:
                f = files[index] if strategy == "reuse" else paths[index].open("rb")
                f.seek(offset)
                block = f.read(65536)
                if strategy == "reopen":
                    f.close()
            assert block == data[pos:pos+65536]
    result = dict(pack_mib=size >> 20, write_ms=write,
                  **{s+"_ms": measure(lambda: read(s)) for s in ("mapped", "reuse", "reopen")})
    for item in maps + files:
        item.close()
    return result


def codec(path):
    dll = ctypes.CDLL(str(path.resolve(strict=True)))
    dll.LZ4_compress_default.argtypes = dll.LZ4_decompress_safe.argtypes = (
        ctypes.c_char_p, ctypes.c_void_p, ctypes.c_int, ctypes.c_int)
    return dll


def compression(dll, data, size):
    parts = [data[i:i+size] for i in range(0, len(data), size)]
    scratch = ctypes.create_string_buffer(size)
    packed = []

    def encode():
        packed.clear()
        for part in parts:
            n = dll.LZ4_compress_default(part, scratch, len(part), len(part)-1)
            packed.append(scratch.raw[:n] if n else part)

    def decode():
        for part, block in zip(parts, packed, strict=True):
            if len(block) < len(part):
                assert dll.LZ4_decompress_safe(block, scratch, len(block), len(part)) == len(part)
                assert scratch.raw[:len(part)] == part

    encode_ms = measure(encode)
    return dict(block_kib=size >> 10, stored=sum(map(len, packed)), encode_ms=encode_ms, decode_ms=measure(decode))


def stream(dll, loose, catalog):
    """Warm, random, full Node mesh objects. Exercise the disk layouts with identical SHA checks."""
    with sqlite3.connect(catalog.resolve().as_uri() + "?mode=ro", uri=True) as db:
        keys = [r[0] for r in db.execute("select distinct object from payloads order by object")]
        if {path.stem for path in (loose / "Bulk").glob("*.bin")} != set(keys):
            raise ValueError("Convert the benchmark loose catalog first so the payload hashes match")
        sample = random.Random(42).sample(keys, 2048)
        maps = {}
        scratch = ctypes.create_string_buffer(65536)

        def read_loose():
            for key in sample:
                data = (loose / "Bulk" / (key + ".bin")).read_bytes()
                assert hashlib.sha256(data).hexdigest() == key

        def read_packed():
            for key in sample:
                size, data = db.execute("select bytes,data from objects where hash=?", (key,)).fetchone()
                assert size <= 65536
                if data is None:
                    pack, pos, n = db.execute("select pack,offset,stored from blocks where object=? and ordinal=0", (key,)).fetchone()
                    if pack not in maps:
                        with (catalog.parent / "Packs" / (pack + ".pack")).open("rb") as file:
                            maps[pack] = mmap.mmap(file.fileno(), 0, access=mmap.ACCESS_READ)
                    data = maps[pack][pos:pos+n]
                    if n < size:
                        assert dll.LZ4_decompress_safe(data, scratch, n, size) == size
                        data = ctypes.string_at(scratch, size)
                assert hashlib.sha256(data).hexdigest() == key

        read_loose()
        read_packed()
        print(json.dumps(dict(objects=len(sample), loose_ms=measure(read_loose), packed_ms=measure(read_packed))))
        for mapping in maps.values():
            mapping.close()
    db.close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("work", type=Path)
    parser.add_argument("node", type=Path)
    parser.add_argument("--lz4", type=Path, help="Local LZ4 shared library for compression tests")
    parser.add_argument("--stream", type=Path, nargs=2, metavar=("LOOSE_DIR", "PACKED_CATALOG"))
    args = parser.parse_args()
    if args.stream and not args.lz4:
        parser.error("--stream requires --lz4")
    node = args.node.read_bytes()
    assert hashlib.sha256(node).hexdigest() == "81eec3b14b8ed25068448ffdc824528d03f1e844b20e017f5c3aab3f076b1fb8"
    if args.lz4:
        dll = codec(args.lz4)
        for size in (64, 256, 1024):
            print(json.dumps(compression(dll, node, size << 10)))
        if args.stream:
            stream(dll, *args.stream)
    samples = [i.to_bytes(4, "little") + node[i:i+(256, 1024, 2048, 8192)[i % 4]-4] for i in range(12000)]
    print(sqlite3.sqlite_version)
    with tempfile.TemporaryDirectory(dir=args.work) as temp:
        for journal in ("delete", "wal"):
            for page in (4096, 16384):
                for threshold in (0, 1024, 4096, 8192):
                    print(json.dumps(catalog(Path(temp), journal, threshold, page, samples)), flush=True)
        for size in (4, 16, 64, 128):
            print(json.dumps(pack_io(Path(temp), node * 4, size << 20)), flush=True)
