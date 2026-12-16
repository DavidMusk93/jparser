# jparser: one build, one implementation.
#
# Development correctness uses Fil-C (`make test-filc`); release artifacts are
# built by Zig's bundled Clang/LLVM (`make release`). The host compiler is only
# a fast local edit loop. There is no second build system and no alternative
# projection path to keep in sync.

CC      ?= cc
CXX     ?= c++
ZIG     ?= zig
FILCC   ?= filcc
# Tests and bench harnesses need Python 3.10+ (zip(strict=), builtin generic
# annotations); the C library itself has no Python dependency.
PYTHON  ?= python3
# Downloading the pinned simdjson archive honours https_proxy, so a restricted
# egress path needs an environment variable, not a source edit.
CURL    ?= curl

VERSION := 0.1.0

CFLAGS  ?= -O2 -g -std=c11 -D_POSIX_C_SOURCE=200809L \
           -Wall -Wextra -Werror -fPIC
INC     := -Iinclude -Isrc

SRCS    := src/jp_parse.c src/jp_plan.c src/jp_string.c src/jp_alloc.c src/jp_buddy.c
OBJS    := $(subst src/,build/,$(SRCS:.c=.o))
SCALAR_OBJS := $(subst src/,build/scalar/,$(SRCS:.c=.o))

# Pinned simdjson: only the single-header amalgamation is compiled, and the
# archive is verified by digest before it is unpacked. Public tag tarball and
# codeload tarball have the same digest for this release.
SIMDJSON_VERSION ?= 3.9.3
SIMDJSON_SHA256  ?= 2e3d10abcde543d3dd8eba9297522cafdcebdd1db4f51b28f3bc95bf1d6ad23c
SIMDJSON_URL     ?= https://github.com/simdjson/simdjson/archive/refs/tags/v$(SIMDJSON_VERSION).tar.gz
SIMDJSON_ARCHIVE := vendor/simdjson-$(SIMDJSON_VERSION).tar.gz
SIMDJSON_ROOT    := build/simdjson-$(SIMDJSON_VERSION)

.PHONY: all test test-scalar test-asan test-filc test-oracle test-bench bench \
        tpch-corpus tpch-bench lint-public lint-docs hooks release clean

all: build/libjparser.a build/libjparser.so build/jparser_test build/jparser_test_stream

build build/scalar build/scalar/obj:
	@mkdir -p $@

$(SIMDJSON_ARCHIVE):
	@mkdir -p vendor
	@echo "fetching simdjson $(SIMDJSON_VERSION)"
	@rm -f $@.tmp
	$(CURL) -fsSL --proto '=https' -o $@.tmp $(SIMDJSON_URL)
	@echo "$(SIMDJSON_SHA256)  $@.tmp" | sha256sum -c -
	@mv $@.tmp $@

$(SIMDJSON_ROOT): $(SIMDJSON_ARCHIVE)
	@mkdir -p $(SIMDJSON_ROOT)
	tar -xzf $(SIMDJSON_ARCHIVE) -C $(SIMDJSON_ROOT) --strip-components=1

# --- library -----------------------------------------------------------------

build/%.o: src/%.c include/jparser.h include/jparser_alloc.h src/jp_internal.h | build
	$(CC) $(CFLAGS) $(INC) -c $< -o $@

build/libjparser.a: $(OBJS)
	ar rcs $@ $^

build/libjparser.so: $(OBJS)
	$(CC) -shared $^ -o $@

# Scalar control: the same sources with compile-time SIMD scanning disabled, so
# a performance result can be split from the vector path rather than assumed.
build/scalar/%.o: src/%.c include/jparser.h include/jparser_alloc.h src/jp_internal.h | build/scalar
	$(CC) $(CFLAGS) $(INC) -DJP_FORCE_SCALAR -c $< -o $@

build/scalar/libjparser.a: $(SCALAR_OBJS)
	ar rcs $@ $^

# --- tests -------------------------------------------------------------------

build/jparser_test: tests/test_jparser.c build/libjparser.a
	$(CC) $(CFLAGS) $(INC) tests/test_jparser.c build/libjparser.a -o $@

build/jparser_matcher_test: tests/test_matcher.c build/libjparser.a
	$(CC) $(CFLAGS) $(INC) tests/test_matcher.c build/libjparser.a -o $@

build/jparser_test_stream: tests/project_stream.c build/libjparser.a
	$(CC) $(CFLAGS) $(INC) tests/project_stream.c build/libjparser.a -o $@

build/jparser_allocator_test: tests/test_allocator.c build/libjparser.a
	$(CC) $(CFLAGS) $(INC) tests/test_allocator.c build/libjparser.a -o $@

# Backing-allocation failure path: only the allocator hooks are redirected, and
# the library sources are compiled into the test so the override is real.
build/jparser_allocator_oom_test: tests/test_allocator.c $(SRCS)
	@mkdir -p build
	$(CC) $(CFLAGS) $(INC) -DJP_TEST_ALLOC_FAILURE \
	  -Daligned_alloc=jp_test_aligned_alloc \
	  tests/test_allocator.c $(SRCS) -o $@

build/jparser_formal_replay_test: tests/test_formal_replay.c build/libjparser.a
	$(CC) $(CFLAGS) $(INC) tests/test_formal_replay.c build/libjparser.a -o $@

build/scalar/jparser_test: tests/test_jparser.c build/scalar/libjparser.a
	$(CC) $(CFLAGS) $(INC) tests/test_jparser.c build/scalar/libjparser.a -o $@

TEST_BINS := build/jparser_test build/jparser_matcher_test \
             build/jparser_allocator_test build/jparser_allocator_oom_test \
             build/jparser_formal_replay_test build/jparser_test_stream

test: $(TEST_BINS)
	./build/jparser_test
	./build/jparser_matcher_test
	./build/jparser_allocator_test
	./build/jparser_allocator_oom_test
	./build/jparser_formal_replay_test
	$(MAKE) test-oracle

test-scalar: build/scalar/jparser_test
	./build/scalar/jparser_test

test-oracle:
	$(PYTHON) -B tests/test_oracle.py
	$(PYTHON) -B -O tests/test_oracle.py
	$(PYTHON) tests/differential.py build/jparser_test_stream

# Same deterministic suite under Fil-C: capability-checked memory, so a stale or
# out-of-bounds access panics instead of quietly producing a plausible span.
test-filc:
	@mkdir -p build/filc
	$(FILCC) -g -std=c11 -Iinclude -Isrc \
	  tests/test_jparser.c $(SRCS) -o build/filc/jparser_test
	$(FILCC) -g -std=c11 -Iinclude -Isrc \
	  tests/test_matcher.c $(SRCS) -o build/filc/jparser_matcher_test
	$(FILCC) -g -std=c11 -Iinclude -Isrc \
	  tests/test_allocator.c $(SRCS) -o build/filc/jparser_allocator_test
	./build/filc/jparser_test
	./build/filc/jparser_matcher_test
	./build/filc/jparser_allocator_test

# What a functional test cannot see: leaks on error paths, OOB on a damaged
# input, undefined behaviour in the escape scanner.
test-asan:
	@mkdir -p build/asan
	$(CC) -O1 -g -std=c11 -Iinclude -Isrc -fsanitize=address,undefined \
	  -fno-omit-frame-pointer tests/test_jparser.c $(SRCS) -o build/asan/jparser_test
	$(CC) -O1 -g -std=c11 -Iinclude -Isrc -fsanitize=address,undefined \
	  -fno-omit-frame-pointer tests/test_allocator.c $(SRCS) -o build/asan/jparser_allocator_test
	ASAN_OPTIONS=detect_leaks=1 ./build/asan/jparser_test
	ASAN_OPTIONS=detect_leaks=1 ./build/asan/jparser_allocator_test

# --- simdjson comparison harness ---------------------------------------------

$(SIMDJSON_ROOT)/singleheader/simdjson.cpp: | $(SIMDJSON_ROOT)

build/simdjson.o: $(SIMDJSON_ROOT)/singleheader/simdjson.cpp
	$(CXX) -O2 -g -std=c++17 -c $< -o $@

build/simdjson_reference.o: bench/simdjson_reference.cpp bench/simdjson_reference.h include/jparser.h | $(SIMDJSON_ROOT) build
	$(CXX) -O2 -g -std=c++17 -Wall -Wextra -Werror -Iinclude -Isrc \
	  -isystem $(SIMDJSON_ROOT)/singleheader -c $< -o $@

# bench_main.c and the bench tests are C: the harness measures a C API, so the
# driver must not be compiled as C++ just because it links C++ objects.
build/bench_main.o: bench/bench_main.c | build
	$(CC) $(CFLAGS) $(INC) -c $< -o $@

build/test_reference.o: bench/test_reference.c | build
	$(CC) $(CFLAGS) $(INC) -c $< -o $@

build/test_batches.o: bench/test_batches.c | build
	$(CC) $(CFLAGS) $(INC) -c $< -o $@

# Same harness and sources, built for AVX2: the vector path is a compile-time
# choice, so the only way to price it is to build both.
build/avx2/libjparser.a: $(SRCS) include/jparser.h include/jparser_alloc.h src/jp_internal.h
	@mkdir -p build/avx2
	@for source in $(SRCS); do \
	  $(CC) $(CFLAGS) -mavx2 $(INC) -c $$source -o build/avx2/$$(basename $$source .c).o || exit 1; \
	done
	ar rcs $@ build/avx2/*.o

build/jparser_bench_avx2: build/bench_main.o build/avx2/libjparser.a build/simdjson_reference.o build/simdjson.o
	$(CXX) -O2 -g -std=c++17 build/bench_main.o \
	  build/simdjson_reference.o build/simdjson.o build/avx2/libjparser.a -o $@

build/jparser_bench: build/bench_main.o build/libjparser.a build/simdjson_reference.o build/simdjson.o
	$(CXX) -O2 -g -std=c++17 build/bench_main.o \
	  build/simdjson_reference.o build/simdjson.o build/libjparser.a -o $@

build/jparser_reference_test: build/test_reference.o build/libjparser.a build/simdjson_reference.o build/simdjson.o
	$(CXX) -O2 -g -std=c++17 build/test_reference.o \
	  build/simdjson_reference.o build/simdjson.o build/libjparser.a -o $@

build/jparser_batch_test: build/test_batches.o build/libjparser.a build/simdjson_reference.o build/simdjson.o
	$(CXX) -O2 -g -std=c++17 build/test_batches.o \
	  build/simdjson_reference.o build/simdjson.o build/libjparser.a -o $@

test-bench: build/jparser_bench build/jparser_reference_test build/jparser_batch_test
	./build/jparser_reference_test
	./build/jparser_batch_test
	$(PYTHON) -B bench/test_bench.py build/jparser_bench

bench: build/jparser_bench

# --- TPC-H corpus and comparison ---------------------------------------------
#
# The corpus is generated, never committed: the official TPC-H generator owns
# the data, and a database dump in a library repository would be an unverifiable
# copy. `TPCH_TBL` points at a `lineitem.tbl` produced by `dbgen -s 1 -T L`.

TPCH_TBL     ?=
TPCH_CORPUS  ?= .tmp/tpch/lineitem-sf1.jsonl
TPCH_PAIRS   ?= 5

NARROW_KEYS := l_orderkey,l_partkey,l_extendedprice,l_discount,l_shipdate,l_returnflag
WIDE_KEYS   := l_orderkey,l_partkey,l_suppkey,l_linenumber,l_quantity,l_extendedprice,l_discount,l_tax,l_returnflag,l_linestatus,l_shipdate,l_commitdate,l_receiptdate,l_shipinstruct,l_shipmode,l_comment

tpch-corpus:
	@test -n "$(TPCH_TBL)" || { \
	  echo "set TPCH_TBL=<path to lineitem.tbl from 'dbgen -s 1 -T L'>"; exit 2; }
	@mkdir -p $(dir $(TPCH_CORPUS))
	$(PYTHON) bench/tpch/tpch_to_jsonl.py --input "$(TPCH_TBL)" --output $(TPCH_CORPUS)

# The measured arm is whatever binary the caller names: the baseline build and an
# explicit AVX2 build are separate arms, so vector width is a measured variable
# rather than an unexplained difference between one host and another.
TPCH_BENCH      ?= build/jparser_bench
TPCH_LABEL_TAG  ?=

tpch-bench: $(TPCH_BENCH)
	@test -f $(TPCH_CORPUS) || { \
	  echo "missing $(TPCH_CORPUS); run 'make tpch-corpus TPCH_TBL=...' first"; exit 2; }
	$(PYTHON) bench/tpch/run_tpch_bench.py --bench $(TPCH_BENCH) \
	  --corpus $(TPCH_CORPUS) --label narrow$(TPCH_LABEL_TAG) --keys $(NARROW_KEYS) \
	  --pairs $(TPCH_PAIRS) --out docs/reports/tpch-lineitem-narrow$(TPCH_LABEL_TAG).json
	$(PYTHON) bench/tpch/run_tpch_bench.py --bench $(TPCH_BENCH) \
	  --corpus $(TPCH_CORPUS) --label wide$(TPCH_LABEL_TAG) --keys $(WIDE_KEYS) \
	  --pairs $(TPCH_PAIRS) --out docs/reports/tpch-lineitem-wide$(TPCH_LABEL_TAG).json

# --- gates -------------------------------------------------------------------

# Public-tree privacy gate: no personal or deployment identifiers in tracked
# files. Assembled from fragments inside the script so it does not match itself.
lint-public:
	@$(PYTHON) scripts/check-public-tree.py

MD_LINT ?= md-lint
DOCS = README.md ALLOCATOR.md docs/benchmark.md docs/contract.md \
       formal/README.md formal/statecharts.md bench/README.md \
       bench/tpch/README.md feedback/README.md \
       feedback/0001-single-build-and-feedback.md \
       feedback/0002-tpch-comparison.md

lint-docs:
	@command -v $(MD_LINT) >/dev/null 2>&1 || { \
	  echo "md-lint not found: build flowkit's src/md_lint or set MD_LINT=<path>"; \
	  exit 2; }
	$(MD_LINT) check $(DOCS)
	$(MD_LINT) format $(DOCS) --check

hooks:
	git config core.hooksPath .githooks
	@echo "hooks installed: .githooks/pre-commit runs lint-public and lint-docs"

# --- release -----------------------------------------------------------------
#
# Zig's bundled Clang/LLVM builds the shipped artifacts. -ffile-prefix-map keeps
# the operator's work directory out of debug info and __FILE__.

release:
	@rm -rf dist/jparser-$(VERSION)-linux-x86_64
	@mkdir -p dist/jparser-$(VERSION)-linux-x86_64/include \
	          dist/jparser-$(VERSION)-linux-x86_64/lib build/release
	$(ZIG) cc -O3 -std=c11 -D_POSIX_C_SOURCE=200809L -fPIC \
	  -ffile-prefix-map=$(CURDIR)=. $(INC) -c src/jp_parse.c -o build/release/jp_parse.o
	$(ZIG) cc -O3 -std=c11 -D_POSIX_C_SOURCE=200809L -fPIC \
	  -ffile-prefix-map=$(CURDIR)=. $(INC) -c src/jp_plan.c -o build/release/jp_plan.o
	$(ZIG) cc -O3 -std=c11 -D_POSIX_C_SOURCE=200809L -fPIC \
	  -ffile-prefix-map=$(CURDIR)=. $(INC) -c src/jp_string.c -o build/release/jp_string.o
	$(ZIG) cc -O3 -std=c11 -D_POSIX_C_SOURCE=200809L -fPIC \
	  -ffile-prefix-map=$(CURDIR)=. $(INC) -c src/jp_alloc.c -o build/release/jp_alloc.o
	$(ZIG) cc -O3 -std=c11 -D_POSIX_C_SOURCE=200809L -fPIC \
	  -ffile-prefix-map=$(CURDIR)=. $(INC) -c src/jp_buddy.c -o build/release/jp_buddy.o
	ar rcs dist/jparser-$(VERSION)-linux-x86_64/lib/libjparser.a build/release/*.o
	$(ZIG) cc -shared build/release/*.o -o dist/jparser-$(VERSION)-linux-x86_64/lib/libjparser.so
	cp include/jparser.h include/jparser_alloc.h dist/jparser-$(VERSION)-linux-x86_64/include/
	cp README.md LICENSE ALLOCATOR.md dist/jparser-$(VERSION)-linux-x86_64/
	@echo "release: dist/jparser-$(VERSION)-linux-x86_64"

clean:
	rm -rf build dist
