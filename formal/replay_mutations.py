"""Replay TLC scenarios and an arena-recreation regression in isolated C mutations."""

import argparse
import difflib
import hashlib
import json
import shutil
import subprocess
from pathlib import Path

LIBRARY = Path(__file__).resolve().parents[1]
REPO = LIBRARY.parents[1]
VARIANTS = {
    "projection": (
        "jp_parse.c",
        "        record_hit(ctx, key, kind, start);\n",
        "        record_hit(ctx, key, kind, start);\n"
        "        if (depth == 1 && ctx->seen == ctx->plan->all_keys) {\n"
        "            ctx->pos = ctx->length;\n"
        "            return 1;\n"
        "        }\n",
        {"status": 5, "required_capacity": 0},
        {"status": 9, "required_capacity": 2},
    ),
    "stale": (
        "jp_buddy.c",
        "arena->generations[block->leaf] != block->generation ||",
        "",
        {"status": 1, "live_blocks": 1},
        {"status": 0, "live_blocks": 0},
    ),
    "trim": (
        "jp_alloc.c",
        "arena->live_blocks == 0 &&",
        "",
        {"released": 0, "first_valid": 1, "second_valid": 1},
        {"first_valid": 0, "second_valid": 1},
    ),
    "cache": (
        "jp_alloc.c",
        "(arena->capacity > target || pool->stats.reserved_bytes - arena->capacity >= target)",
        "(target <= pool->capacity_limit)",
        {"released": 0, "reserved": 196608, "target": 131072},
        {"reserved": 65536, "target": 131072},
    ),
    "recreate": (
        "jp_alloc.c",
        "    *arena = (JpArena){0};\n",
        "    *arena = (JpArena){0};\n    pool->generation = 0;\n",
        {"status": 1, "stale_valid": 0, "live_blocks": 1},
        {"status": 0, "stale_valid": 1, "live_blocks": 0},
    ),
}


def sha256(path):
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def run_saved(command, destination):
    result = subprocess.run(command, capture_output=True, text=True, check=False, timeout=120)
    destination.with_suffix(".stdout").write_text(result.stdout)
    destination.with_suffix(".stderr").write_text(result.stderr)
    return result


def materialize(destination, mutation=None):
    destination.mkdir()
    shutil.copytree(LIBRARY / "src", destination / "src")
    shutil.copytree(LIBRARY / "include", destination / "include")
    shutil.copy2(LIBRARY / "tests/test_formal_replay.c", destination / "replay.c")
    if mutation is not None:
        filename, before, after, _, _ = VARIANTS[mutation]
        source = destination / "src" / filename
        original = source.read_text()
        if original.count(before) != 1:
            raise ValueError(f"{mutation}: guard anchor is not unique in current source")
        changed = original.replace(before, after, 1)
        source.write_text(changed)
        patch = difflib.unified_diff(
            original.splitlines(keepends=True), changed.splitlines(keepends=True),
            fromfile=f"a/src/{filename}",
            tofile=f"b/src/{filename}",
        )
        (destination / "mutation.patch").write_text("".join(patch))


def compile_replay(args, directory):
    executable = directory / "replay"
    command = [
        str(args.cc), *args.cflag, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
        "-I", str(directory / "include"), *map(str, sorted((directory / "src").glob("*.c"))),
        str(directory / "replay.c"), "-o", str(executable),
    ]
    result = run_saved(command, directory / "compile")
    if result.returncode != 0:
        raise RuntimeError(f"compilation failed; see {directory / 'compile.stderr'}")
    return executable, command


def check_replay(executable, name, expected, returncode, destination):
    result = run_saved([str(executable), name], destination)
    if result.returncode != returncode:
        raise RuntimeError(f"{name}: unexpected exit {result.returncode}, expected {returncode}")
    actual = json.loads(result.stdout)
    fields_match = all(actual.get(key) == value for key, value in expected.items())
    if actual.get("trace") != name or not fields_match:
        raise RuntimeError(f"{name}: observed {actual}, expected {expected}")
    if name in {"trim", "cache"} and returncode == 1 and actual.get("released", 0) <= 0:
        raise RuntimeError(f"{name} mutation did not reclaim backing storage")
    return {"returncode": result.returncode, "observed": actual}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", type=Path, required=True)
    parser.add_argument("--cflag", action="append", default=[])
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    args.out = args.out.resolve()
    if args.out.exists() or args.out.is_relative_to(LIBRARY):
        parser.error("--out must be a fresh directory outside the library")
    args.out.mkdir(parents=True)
    sources = sorted((LIBRARY / "src").glob("*.[ch]"))
    sources += sorted((LIBRARY / "include").glob("*.h"))
    sources += [LIBRARY / "tests/test_formal_replay.c", Path(__file__).resolve()]
    identities = {str(path.relative_to(REPO)): sha256(path) for path in sources}
    version = run_saved([str(args.cc), *args.cflag, "--version"], args.out / "compiler")
    if version.returncode != 0:
        raise RuntimeError("compiler identity unavailable")
    original = args.out / "original"
    materialize(original)
    original_binary, original_command = compile_replay(args, original)
    outcomes = {}
    for name, (_, _, _, expected, mutated_expected) in VARIANTS.items():
        before = check_replay(original_binary, name, expected, 0, original / name)
        changed = args.out / name
        materialize(changed, name)
        binary, command = compile_replay(args, changed)
        after = check_replay(binary, name, mutated_expected, 1, changed / "result")
        outcomes[name] = {
            "normal": before, "mutation": after, "command": command,
            "binary_sha256": sha256(binary), "patch_sha256": sha256(changed / "mutation.patch"),
        }
    if identities != {str(path.relative_to(REPO)): sha256(path) for path in sources}:
        raise RuntimeError("canonical sources changed during replay")
    receipt = {
        "schema_version": 1, "status": "passed", "source_sha256": identities,
        "compiler": version.stdout, "original_command": original_command,
        "original_binary_sha256": sha256(original_binary), "replays": outcomes,
        "boundary": (
            "Four synthetic TLC scenarios plus a separate arena-recreation regression replayed "
            "in current C; five deliberately mutated copies must fail. The recreation regression "
            "is not a TLC trace. This is not an observed production bug or an unbounded proof."
        ),
    }
    (args.out / "receipt.json").write_text(json.dumps(receipt, indent=2) + "\n")
    print(json.dumps({
        "status": "passed", "replays": len(outcomes), "receipt": str(args.out / "receipt.json"),
    }))


if __name__ == "__main__":
    main()
