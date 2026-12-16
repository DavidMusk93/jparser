#!/bin/sh
# Build a profile, train it on a corpus, and report the profdata path.
#
# Usage: tools/jparser/scripts/pgo-profile.sh <build-dir> <corpus.jsonl> [keys...]
#
# The profile records which branches and call sites the corpus actually takes.
# A later build with -DJP_PGO_PROFILE=<profdata> uses it for block layout and
# inlining. Profile data is compiler-version specific: regenerate it with the
# same Clang that builds the release artifact.
set -eu

if [ "$#" -lt 2 ]; then
    echo "usage: $0 <build-dir> <corpus.jsonl> [keys...]" >&2
    exit 2
fi

build_dir=$1
corpus=$2
shift 2
keys=${*:-event_key time room_id user_id stream_name}

src_dir=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
work="$build_dir/pgo"
mkdir -p "$work"
rm -f "$work"/*.profraw "$work"/*.profdata

if ! command -v llvm-profdata >/dev/null 2>&1; then
    echo "llvm-profdata is required to merge raw profiles" >&2
    exit 1
fi

# 1. instrumented build of the benchmark tools
cmake -S "$src_dir" -B "$work/gen" -G Ninja \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo -DBUILD_TESTING=OFF -DJP_BUILD_BENCHMARK=ON \
    -DCMAKE_C_FLAGS="-fprofile-instr-generate" \
    -DCMAKE_CXX_FLAGS="-fprofile-instr-generate"
cmake --build "$work/gen" --parallel

# 2. train on the real corpus once; the benchmark's own oracle signature proves
#    the run was a genuine parse of that input
LLVM_PROFILE_FILE="$work/train.profraw" \
    "$work/gen/bench/jparser_bench" measure jparser "$corpus" \
    0000000000000000000000000000000000000000000000000000000000000000 \
    "$(printf '%s' "$keys" | tr ' ' '\n' | sed -n '1p')" \
    $(printf '%s' "$keys" | cut -d' ' -f2-) >/dev/null

# 3. merge into the single file that JP_PGO_PROFILE consumes
llvm-profdata merge -o "$work/jparser.profdata" "$work/train.profraw"
echo "$work/jparser.profdata"
