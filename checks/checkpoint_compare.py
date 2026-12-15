"""Compare a known patched Windows opening snapshot to native V4. Read-only."""
import argparse
from collections import defaultdict
import hashlib
import json
import math
from pathlib import Path
import struct
import sys

REFERENCES = {
    "d7839460c5238ddb86183f7d269b16905fa2aa81170a8d2e3de5de93d0ba102c",
    "2de7c225a1b730047f25fce4e3b7d5344c5f8e0ffd025c017c6a09803325eb10",
}
# Both verified files share record offsets through the player matrix.
TAILS = {6585:571, 7300:571, 8014:566, 8744:571, 9459:571, 10171:571,
         10883:571, 11595:571, 12309:571, 13023:571, 13736:571, 14450:571,
         15162:571, 15876:673, 16692:566, 36679:566, 106983:566}


def require(condition, message):
    if not condition:
        raise ValueError(message)


class Reader:
    def __init__(self, data):
        self.data = data
        self.at = 0

    def take(self, length):
        start = self.at
        self.at += length
        require(self.at <= len(self.data), f"Truncated at {start}")
        return self.data[start:self.at]

    def word(self):
        return int.from_bytes(self.take(4), "little")

    def flag(self):
        flag = self.take(1)[0]
        require(flag in (0, 1), f"Invalid flag at {self.at - 1}")
        return flag

    def text(self):
        return self.take(self.word())

    def matrix(self):
        matrix = struct.unpack("<16f", self.take(64))
        require(all(map(math.isfinite, matrix)), "Nonfinite transform")
        return matrix


def reference(data):
    require(hashlib.sha256(data).hexdigest() in REFERENCES, "Unknown Windows checkpoint")
    r = Reader(data)
    r.take(4)
    require(r.text() == r.text() == b"surlar_1" and r.word() == 4, "Unexpected scene")
    for _ in range(4):
        offset = r.at
        require(r.word() == 1, "Unexpected camera prefix")
        yield (r.text(), b"", 3), (offset, None, r.matrix())
    require(r.word() == 753, "Unexpected entity count")
    for _ in range(753):
        offset = r.at
        kind = r.take(1)[0]
        key = (r.text(), r.text(), kind)
        r.take(4)
        visible = r.flag()
        # Material names have no observed count. Require the affine matrix row.
        while struct.unpack_from("<I12xI12xI12xI", data, r.at + 12) != (0, 0, 0, 0x3f800000):
            material = r.text()
            require(material and material.isascii(), "Invalid material span")
        yield key, (offset, visible, r.matrix())
        if kind == 1:
            r.take(TAILS[offset])
    require(r.at == 133967, "Unexpected end of player matrix")


def skip_model(r, depth=0):
    require(depth <= 64, "Excessive nesting")
    r.text()
    r.text()
    r.take(1 + 64 + 4 + 2 + 4)
    if r.flag():
        r.text()
        if r.flag():
            r.text()
        if r.flag():
            r.take(64)
    for _ in range(r.word()):
        r.text()
        r.text()
        r.take(64 * r.word() + 9)
        if r.flag():
            for _ in range(r.word()):
                r.take(8)
                r.text()
                r.take(4)
    for _ in range(r.word()):
        skip_model(r, depth + 1)


def native(data):
    r = Reader(data)
    yield from native_entities(r)


def native_entities(r):
    data = r.data
    require(r.take(8) == b"PUSUNSV4" and r.word() == len(data)-44, "Invalid V4 envelope")
    require(r.take(32) == hashlib.sha256(data[44:]).digest(), "Invalid V4 digest")
    require(r.text() == b"surlar_1", "Wrong level")
    for _ in range(3):
        r.text()
    r.take(16 + 16 + 8 + 8 + 8)  # clocks, handles, scheduler and view settings
    r.take(12 + 64 + 12 + 9)  # camera and control flags
    r.take(1 + 4 + 16 + 12 + 4 + 7 + 4)  # fog, environment, effects and transition
    for _ in range(7):
        r.text()
    r.take(2)
    for _ in range(r.word()):
        offset = r.at
        r.word()
        key = (r.text(), r.text(), r.word())
        alive, visible = r.flag(), r.flag()
        pos = struct.unpack("<3f", r.take(12))
        matrix = r.matrix()
        require(all(map(math.isfinite, pos)), "Nonfinite position")
        r.take(12 + 1 + 48 + 1)
        skip_model(r)
        if alive and key != (b"main_camera_nosave", b"", 3):
            yield key, (offset, visible, matrix[:12] + pos + matrix[15:])


def read_save(path):
    with path.open("rb") as stream:
        limit = 128 * 1024 * 1024
        data = stream.read(limit + 1)
        require(len(data) <= limit, "Checkpoint exceeds save limit")
        return data


def compare(windows, linux):
    groups = defaultdict(list)
    for key, entity in native(linux):
        groups[key].append(entity)
    totals = dict(matched=0, position_equal=0, basis_equal=0, flag_equal=0)
    differences = []
    # Reserve exact tuples first. Some repeated props share a position but
    # have different orientations, and save order differs between engines.
    def rank(record, candidate):
        _, flag, matrix = record
        _, visible, actual = candidate
        return (math.dist(matrix[12:15], actual[12:15]),
                max(abs(x-y) for x, y in zip(matrix[:12], actual[:12])),
                flag is not None and flag != visible)

    pending = []
    for key, record in reference(windows):
        candidates = groups[key]
        match = next((c for c in candidates if rank(record, c) == (0, 0, False)), None)
        if match is None:
            pending.append((key, record))
            continue
        candidates.remove(match)
        totals["matched"] += 1
        totals["position_equal"] += 1
        totals["basis_equal"] += 1
        totals["flag_equal"] += record[1] is not None

    for key, (offset, flag, matrix) in pending:
        candidates = groups[key]
        require(candidates, f"Missing entity {key!r}")
        pos = matrix[12:15]
        item = min(candidates, key=lambda c: rank((offset, flag, matrix), c))
        candidates.remove(item)
        address, visible, actual = item
        delta = math.dist(pos, actual[12:15])
        basis = max(abs(x-y) for x, y in zip(matrix[:12], actual[:12]))
        totals["matched"] += 1
        totals["position_equal"] += delta == 0
        totals["basis_equal"] += basis == 0
        totals["flag_equal"] += flag == visible
        if delta or basis or (flag is not None and flag != visible):
            differences.append(dict(name=key[0].decode("cp1254"), reference_offset=offset,
                                    native_offset=address, position=pos, native_position=actual[12:15],
                                    distance=delta, basis_max_delta=basis, flag=flag, visible=visible))
    require(not any(groups.values()), "Additional live native entities")
    return dict(reference="patched Windows", reference_sha256=hashlib.sha256(windows).hexdigest(),
                native_sha256=hashlib.sha256(linux).hexdigest(), totals=totals,
                differences=differences)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("windows", type=Path)
    parser.add_argument("linux", type=Path)
    args = parser.parse_args()
    try:
        result = compare(read_save(args.windows), read_save(args.linux))
    except (ValueError, OSError, struct.error) as error:
        print(json.dumps(dict(error=str(error))))
        sys.exit(2)
    print(json.dumps(result, indent=2))
    sys.exit(1 if result["differences"] else 0)
