"""Builds payload/GardenLamps.ts4script. Needs CPython 3.7, the version inside the game,
and an installed game: colour, reach and place of every lamp come from its LITE entries.

    py -3.7 -I lamps\\build.py --game "D:\\Games\\The Sims 4"
"""
import argparse
import collections
import hashlib
import importlib.util
import marshal
import math
import mmap
import os
from pathlib import Path
import struct
import zipfile
import zlib

ROOT = Path(__file__).resolve().parent
LIGHT = 0x03B4C61D


def entries(raw):
    """Parse only DBPF index records, including packages with common TGI fields."""
    if raw[:4] != b'DBPF':
        raise ValueError('Not a DBPF')
    count, start, size = struct.unpack_from('<III', raw, 36)
    # Many packs ship an empty 96-byte patch package without any index.
    if not count:
        return
    start = struct.unpack_from('<Q', raw, 64)[0] or start
    flags, = struct.unpack_from('<I', raw, start)
    if flags >= 8 or size < 4 or start+size > len(raw):
        raise ValueError('Unexpected DBPF index')
    pos = start+4
    common = {}
    for i in range(3):
        if flags & (1 << i):
            common[i], = struct.unpack_from('<I', raw, pos)
            pos += 4
    # Current Steam client packs have flat 32-byte rows.
    if not flags and size == 4+32*count:
        for t, group, hi, lo, offset, stored, length, mode in struct.iter_unpack(
                '<8I', memoryview(raw)[pos:start+size]):
            if t == LIGHT:
                yield (group, hi << 32 | lo), offset, stored & 0x7fffffff, length, mode & 65535
        return
    row = struct.Struct('<%dI' % (7-len(common)))
    for _ in range(count):
        fields = row.unpack_from(raw, pos)
        pos += row.size
        parts = iter(fields)
        t, group, hi, lo = (common[i] if i in common else next(parts) for i in range(4))
        offset, stored, length = fields[-3:]
        mode = 0
        if stored >> 31:
            mode, = struct.unpack_from('<I', raw, pos)
            pos += 4
        if t == LIGHT:
            yield (group, hi << 32 | lo), offset, stored & 0x7fffffff, length, mode & 65535
    if pos != start+size:
        raise ValueError('Incorrect DBPF row lengths')


def parse(key, data):
    """Single public RCOL chunk, LITE v8, 128-byte sources + 56-byte blockers."""
    if len(data) < 60 or struct.unpack_from('<5I', data) != (3, 1, 0, 0, 1):
        return ()
    instance, kind, group, offset, size = struct.unpack_from('<Q4I', data, 20)
    if (group, instance) != key or kind != LIGHT or offset != 44 or offset+size != len(data):
        return ()
    magic, version, remaining, sources, blockers, _ = struct.unpack_from('<4sIIBBH', data, offset)
    # The v8 header advances by 14 per blocker, while its record spans 56 bytes.
    # Old v6 chunks of the base client all have a v8 successor in its patch.
    if ((magic, version) != (b'LITE', 8) or remaining != 4+128*sources+14*blockers or
            size != 16+128*sources+56*blockers):
        return ()
    result = []
    for i in range(sources):
        row = struct.unpack_from('<I31f', data, offset+16+128*i)
        # Exclude windows, sunlight, world lights and ambient/unspecified entries.
        if row[0] not in (3, 4, 5, 6, 9, 10) or not all(math.isfinite(x) for x in row):
            continue
        if not (0 < row[7] <= 1000 and 0 <= row[8] < row[9] <= 100 and row[9] >= .5):
            continue
        if not (min(row[4:7]) >= 0 and 0 < max(row[4:7]) <= 4 and max(map(abs, row[1:4])) <= 16):
            continue
        # The installed v8 data puts direction at floats 17..19, after
        # nine shared parameters absent from the older published format.
        values = row[1:11]+row[17:21]
        result.append((row[0],)+tuple(round(x, 6) for x in values))
    return tuple(result)


def parse_windows(key, data):
    """Windows, glass doors and arches: type 7 is a rectangle, 8 is round."""
    if len(data) < 60 or struct.unpack_from('<5I', data) != (3, 1, 0, 0, 1):
        return ()
    instance, kind, group, offset, size = struct.unpack_from('<Q4I', data, 20)
    if (group, instance) != key or kind != LIGHT or offset != 44 or offset+size != len(data):
        return ()
    magic, version, _, sources, blockers, _ = struct.unpack_from('<4sIIBBH', data, offset)
    if (magic, version) != (b'LITE', 8) or size != 16+128*sources+56*blockers:
        return ()
    result = []
    for i in range(sources):
        row = struct.unpack_from('<I31f', data, offset+16+128*i)
        if row[0] not in (7, 8) or not all(math.isfinite(x) for x in row):
            continue
        # Skylights would need another plane, there is one such entry.
        if not (0 < row[7] <= 1000 and 0 <= row[8] < row[9] <= 100 and abs(row[18]) < .01):
            continue
        # A round one has a radius, the square of the same area comes close.
        width, height = row[23:25] if row[0] == 7 else (1.77*row[23],)*2
        if not (.1 <= width <= 16 and .1 <= height <= 16 and max(map(abs, row[1:4])) <= 16):
            continue
        result.append(tuple(round(x, 4) for x in row[1:10]+row[17:20]+(width, height)))
    return tuple(result)


def scan(package, lookup, totals, parser=parse):
    with package.open('rb') as f, mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ) as data:
        for key, offset, stored, length, mode in entries(data):
            totals['resources'] += 1
            # A patch can intentionally remove the older model's sources.
            lookup.pop(key, None)
            if not stored or mode == 0xffe0:
                totals['deleted'] += 1
                continue
            if (mode not in (0, 0x5a42) or length > 65536 or stored > 65536 or
                    offset+stored > len(data)):
                totals['unsupported'] += 1
                continue
            payload = data[offset:offset+stored]
            if mode == 0x5a42:
                payload = zlib.decompress(payload)
            if len(payload) != length:
                raise ValueError('Invalid LITE length')
            rows = parser(key, payload)
            if rows:
                lookup[key] = rows


def catalog(game, parser=parse):
    lookup = {}
    totals = collections.Counter()
    clients = [game/'Data/Client']
    # Only genuinely installed expansions. A Delta directory alone can
    # exist for an unowned pack in a base-game installation.
    for folder in sorted(game.glob('[EGSF]P[0-9][0-9]')):
        if folder.is_dir():
            clients.extend((folder, game/'Delta'/folder.name))
    for folder in clients:
        for filename in ('ClientFullBuild0.package', 'ClientDeltaBuild0.package'):
            path = folder / filename
            if path.is_file():
                scan(path, lookup, totals, parser)
                totals['packages'] += 1
    if not lookup:
        raise ValueError('No matching LITE v8 entries')
    totals.update(models=len(lookup), emitters=sum(map(len, lookup.values())))
    return dict(sorted(lookup.items())), dict(totals)


def build(game, target):
    if importlib.util.MAGIC_NUMBER != b'B\r\r\n':
        raise RuntimeError('Build with CPython 3.7')
    source = (ROOT/'garden_lamps.py').read_text(encoding='utf-8')
    marker = '_CATALOG = {}'
    if source.count(marker) != 1:
        raise ValueError('Missing source marker')
    second = '_WINDOWS = {}'
    if source.count(second) != 1:
        raise ValueError('Missing marker of windows')
    data, summary = catalog(game)
    panes, found = catalog(game, parse_windows)
    print('windows', found)
    code = compile(source.replace(marker, '_CATALOG = '+repr(data)).replace(second, '_WINDOWS = '+repr(panes)),
                   'garden_lamps.py', 'exec', optimize=0)
    payload = importlib.util.MAGIC_NUMBER+bytes(12)+marshal.dumps(code)
    temporary = target.with_suffix('.tmp')
    try:
        with zipfile.ZipFile(temporary, 'w') as archive:
            archive.writestr(zipfile.ZipInfo('garden_lamps.pyc'), payload)
        os.replace(str(temporary), str(target))
    finally:
        if temporary.exists():
            temporary.unlink()
    print(summary)
    print(hashlib.sha256(target.read_bytes()).hexdigest(), target)


if __name__ == '__main__':
    args = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    args.add_argument('--game', required=True, type=Path)
    args.add_argument('--out', default=ROOT.parent/'payload/GardenLamps.ts4script', type=Path)
    args = args.parse_args()
    build(args.game, args.out)
