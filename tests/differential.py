"""Independent CPython JSON oracle for the C test transport, not a dispatcher."""

import argparse
import json
import random
import struct
import subprocess
from dataclasses import dataclass
from json.decoder import WHITESPACE


class ObjectPairs(list):
    """Keep duplicate keys distinct from JSON arrays."""


@dataclass(frozen=True)
class NumberToken:
    """Retain number syntax without machine conversion or range limits."""

    lexeme: str


KEYS = ["a", "b", "time", "event_key", "room_id", "prefix", "prefix_tail", "", "music_\U0001d11e"]


def reject_constant(value):
    raise ValueError(value)


DECODER = json.JSONDecoder(object_pairs_hook=ObjectPairs, parse_int=NumberToken,
                           parse_float=NumberToken, parse_constant=reject_constant)


def unicode_valid(item):
    if isinstance(item, str):
        item.encode("utf-8", errors="strict")
    elif isinstance(item, ObjectPairs):
        for key, child in item:
            unicode_valid(key)
            unicode_valid(child)
    elif isinstance(item, list):
        for child in item:
            unicode_valid(child)


def load(raw):
    value = DECODER.decode(raw.decode("utf-8"))
    unicode_valid(value)
    return value


def kind(value):
    if isinstance(value, str):
        return 1
    if isinstance(value, NumberToken):
        return 2
    if isinstance(value, ObjectPairs):
        return 3
    if isinstance(value, list):
        return 4
    if value is True:
        return 5
    if value is False:
        return 6
    if value is None:
        return 7
    raise TypeError(f"unexpected JSON value: {type(value)}")


def selected_spans(raw, keys):
    """Validate the whole root object and independently locate selected values."""
    text = raw.decode("utf-8")
    key_ids = {key: index for index, key in enumerate(keys)}
    selected = []
    char_cursor = byte_cursor = 0

    def byte_offset(end):
        nonlocal char_cursor, byte_cursor
        # Each source interval is encoded once, never an ever-growing prefix.
        byte_cursor += len(text[char_cursor:end].encode("utf-8"))
        char_cursor = end
        return byte_cursor

    cursor = WHITESPACE.match(text, 0).end()
    if not text.startswith("{", cursor):
        raise ValueError("expected root object")
    cursor = WHITESPACE.match(text, cursor + 1).end()
    if not text.startswith("}", cursor):
        while True:
            key, cursor = DECODER.raw_decode(text, cursor)
            if not isinstance(key, str):
                raise ValueError("expected object key string")
            unicode_valid(key)
            cursor = WHITESPACE.match(text, cursor).end()
            if not text.startswith(":", cursor):
                raise ValueError("expected colon")
            start = WHITESPACE.match(text, cursor + 1).end()
            value, cursor = DECODER.raw_decode(text, start)
            unicode_valid(value)
            if key in key_ids:
                offset = byte_offset(start)
                length = byte_offset(cursor) - offset
                selected.append((key_ids[key], kind(value), offset, length))
            cursor = WHITESPACE.match(text, cursor).end()
            if text.startswith("}", cursor):
                break
            if not text.startswith(",", cursor):
                raise ValueError("expected comma or closing brace")
            cursor = WHITESPACE.match(text, cursor + 1).end()
    if WHITESPACE.match(text, cursor + 1).end() != len(text):
        raise ValueError("trailing input")
    return selected


def cases(seed, count):
    rng = random.Random(seed)
    names = KEYS + ["ignored", "a_suffix", "pre_a", "x\0y"]
    strings = ["", '"a":null', "\\", "\n\r\t", "\0", "ascii" * 40,
               "\u00a0\u20ac\U0001f600", "\u007f"]

    def quoted(text):
        return json.dumps(text, ensure_ascii=rng.choice([True, False]))

    def value(depth):
        shape = rng.randrange(8 if depth else 5)
        if shape == 0:
            return quoted(rng.choice(strings))
        if shape == 1:
            return str(rng.randrange(-100000, 100000))
        if shape == 2:
            return rng.choice(["0.0", "-0", "1e-20", "1.234e+10"])
        if shape == 3:
            return rng.choice(["true", "false", "null"])
        if shape == 4:
            return quoted("x" * rng.randrange(256))
        if shape == 5:
            return "[" + ",".join(value(depth - 1) for _ in range(rng.randrange(6))) + "]"
        return obj(depth - 1)

    def obj(depth):
        return "{" + ",".join(quoted(rng.choice(names)) + ":" + value(depth)
                              for _ in range(rng.randrange(18))) + "}"

    yield b""
    yield b"\xef\xbb\xbf{}"
    yield b'{"a":1,"a":null,"a":2}'
    yield b'{"a":0,"skip":"\\ud800"}'
    yield b'{"\\u0061":true}'
    for _ in range(count):
        raw = obj(3).encode("utf-8")
        yield raw
        yield b" \t\r\n" + raw + b"\n"
        yield raw[:rng.randrange(len(raw))]
        pos = rng.randrange(len(raw))
        yield raw[:pos] + bytes([rng.randrange(256)]) + raw[pos + 1:]
        yield raw + rng.choice([b"x", b"\0", b" false"])


def verify(raw, actual, index, keys=KEYS):
    try:
        selected = selected_spans(raw, keys)
        valid = True
    except (ValueError, UnicodeError):
        valid = False
    if (actual["status"] == 0) != valid:
        raise AssertionError((index, raw, actual, "validity"))
    if not valid:
        if actual["matches"] or not 0 <= actual["error_offset"] <= len(raw):
            raise AssertionError((index, raw, actual, "invalid-document metadata"))
        return
    if len(selected) != len(actual["matches"]):
        raise AssertionError((index, raw, actual, selected, "match count"))
    for expected, found in zip(selected, actual["matches"], strict=True):
        if expected != tuple(found):
            raise AssertionError((index, raw, actual, expected, "exact selected span"))
    seen = {key_id for key_id, _, _, _ in selected}
    missing = sum(1 << i for i in range(len(keys)) if i not in seen)
    if actual["missing_mask"] != missing:
        raise AssertionError((index, raw, actual, missing, "missing mask"))
    ids = [key_id for key_id, _, _, _ in selected]
    if bool(actual["monotone"]) != (ids == sorted(ids)):
        raise AssertionError((index, raw, actual, "monotone"))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("runner")
    parser.add_argument("--count", type=int, default=4000)
    parser.add_argument("--seed", type=int, default=20261127)
    args = parser.parse_args()
    inputs = list(cases(args.seed, args.count))
    framed = b"".join(struct.pack("<I", len(raw)) + raw for raw in inputs)
    run = subprocess.run([args.runner, *KEYS], input=framed, capture_output=True, check=True)
    lines = run.stdout.splitlines()
    if len(lines) != len(inputs):
        raise AssertionError((len(lines), len(inputs), run.stderr, "response count"))
    for index, (raw, line) in enumerate(zip(inputs, lines, strict=True)):
        verify(raw, json.loads(line), index)
    print(json.dumps({"status": "passed", "documents": len(inputs), "seed": args.seed,
                      "oracle": "CPython json, duplicate-preserving, strict Unicode"}))


if __name__ == "__main__":
    main()
