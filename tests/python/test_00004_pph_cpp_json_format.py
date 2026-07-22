import json
from io import StringIO

from pph import PphHashTable, PphKeyFunctions, PphRandomNumber

WORDS = [
    "alpha", "bravo", "charlie", "delta", "echo", "foxtrot",
    "golf", "hotel", "india", "juliett", "kilo", "lima",
]


def _build_table(words):
    rn = PphRandomNumber()
    for uuid in PphKeyFunctions().keys:
        for _ in range(3):
            table = PphHashTable()
            table.key_function_uuid = uuid
            table.seed = rn.next()
            for word in words:
                table[word] = word
            if table.initialize():
                return table
    raise AssertionError("could not build a hash table")


# save() writes the versioned JSON (v2) format
def test_00004_save_writes_json_v2():
    table = _build_table(WORDS)

    stream = StringIO()
    assert table.save(stream) is True

    doc = json.loads(stream.getvalue())

    assert doc["format"] == "pph"
    assert doc["version"] == 2
    assert doc["key_function"] == table.key_function_uuid
    assert doc["table"]["n"] == len(WORDS)
    # every slot row is [index, key, value, hash_index]
    slot_keys = {row[1] for row in doc["slots"]}
    assert slot_keys == set(WORDS)


# a saved table can be loaded again (JSON round trip)
def test_00004_json_round_trip():
    table = _build_table(WORDS)

    stream = StringIO()
    assert table.save(stream) is True

    stream.seek(0)
    loaded = PphHashTable()
    assert loaded.load(stream) is True
    assert sorted(loaded.keys) == sorted(WORDS)


# the legacy (v1) line-oriented format is still readable
def test_00004_legacy_format_still_loads():
    import os

    here = os.path.dirname(os.path.abspath(__file__))
    legacy_path = os.path.join(here, os.pardir, os.pardir,
                               "examples", "data", "SQLkeywords.hash")

    table = PphHashTable()
    with open(legacy_path, "r") as f:
        assert table.load(f) is True

    keys = list(table.keys)
    assert len(keys) == 335
    assert "SELECT" in keys and "WHERE" in keys
