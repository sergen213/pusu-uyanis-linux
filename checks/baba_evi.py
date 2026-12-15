"""Check native Baba Evi script flags from the opening through the house exit."""
import argparse
import hashlib
import json
from pathlib import Path

from checkpoint_compare import Reader, native_entities, read_save, require


def variables(data):
    r = Reader(data)
    for _ in native_entities(r):
        pass
    # Game::write_save V4 after the entity table. Skip counted records, never
    # scan for a flag name that could also appear in an event or subtitle.
    r.take(24 * r.word())  # explosions
    for _ in range(3):  # actors, effects, physical materials
        r.take(r.word())
    for _ in range(r.word()):  # character controllers
        r.word()
        r.text()
        r.take(42)
        r.text()
        r.word()
    for _ in range(r.word()):  # keyframe controllers
        for _ in range(3):
            r.text()
        r.take(28)
        for stride in (4, 4, 64):
            r.take(stride * r.word())
        r.take(8)
        r.take(64 * r.word())
    for _ in range(r.word()):
        r.text()
        r.take(16)  # timer offset and serial
    r.take(r.word())  # trigger membership
    r.take(8 * r.word())  # active triggers
    for _ in range(r.word()):
        r.text()
        r.text()
        r.take(20)
        r.take(8 * r.word())
    result = {}
    for _ in range(r.word()):
        offset = r.at
        name = r.text().decode('latin1')
        kind, value, owned = r.word(), r.word(), r.flag()
        text = r.text()
        require(owned or not text, f"Unowned text for {name}")
        require(name not in result, f"Duplicate variable {name}")
        result[name] = (kind, value, owned, offset)
    # Check the boundaries of the trailing media and UI sections. Game::load
    # remains responsible for semantic validation of the whole checkpoint.
    r.word()
    sounds = r.word()
    require(sounds <= 4096, "Invalid sound count")
    for _ in range(sounds):
        r.take(8)
        r.text()
        r.take(39)
    for _ in range(6):
        r.text()
    r.take(24)
    for _ in range(6):
        r.flag()
    require(r.at == len(data), "Extra checkpoint data")
    return result


FLAGS = ('adam_0_oldu', 'adam_1_oldu', 'adam_2_oldu', 'butun_adamlar_oldu',
         'aylin_tel_on_use_delete', 'fatih_evden_cikabilir', 'beyaz_odaya_gecildi')


def inspect(path, phone, exit_save):
    data = read_save(path)
    state = variables(data)
    rows = {}
    checks = dict.fromkeys(FLAGS, phone)
    checks['save_01_kullanildi'] = exit_save
    for name, expected in checks.items():
        require(name in state, f"{path}: missing {name}")
        kind, value, owned, offset = state[name]
        require((kind, value, owned) == (0, expected, 0),
                f"{path}: {name} at {offset} has type {kind}, value {value}, owned {owned}, expected integer {expected}")
        rows[name] = dict(offset=offset, value=value)
    return dict(file=path.name, sha256=hashlib.sha256(data).hexdigest(), flags=rows)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('directory', type=Path)
    directory = parser.parse_args().directory
    print(json.dumps([inspect(directory/'surlar_1_0.psv', 0, 0),
                      inspect(directory/'_beyaz_odaya_gecmeden_once.psv', 1, 0),
                      inspect(directory/'surlar_1_1.psv', 1, 1)], indent=2))
