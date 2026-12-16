#include "jp_internal.h"

#include <string.h>
#if !defined(JP_FORCE_SCALAR) && defined(__AVX2__)
#include <immintrin.h>
#elif !defined(JP_FORCE_SCALAR) && defined(__SSE2__)
#include <emmintrin.h>
#endif

int jp_fail(JpContext *ctx, JparserStatus error) {
    ctx->error = error;
    ctx->error_offset = ctx->pos;
    return 0;
}

static void whitespace(JpContext *ctx) {
    while (ctx->pos < ctx->length) {
        const unsigned char byte = ctx->input[ctx->pos];
        if (byte != ' ' && byte != '\t' && byte != '\r' && byte != '\n')
            break;
        ++ctx->pos;
    }
}

static int take(JpContext *ctx, unsigned char expected) {
    if (ctx->pos == ctx->length || ctx->input[ctx->pos] != expected)
        return 0;
    ++ctx->pos;
    return 1;
}

#if !defined(JP_FORCE_SCALAR) && defined(__AVX2__)
static size_t digits_block_run(const unsigned char *in, size_t length) {
    size_t pos = 0;
    while (length - pos >= 32) {
        __m256i bytes;
        memcpy(&bytes, in + pos, sizeof(bytes));
        const __m256i lo = _mm256_set1_epi8('0');
        const __m256i hi = _mm256_set1_epi8('9');
        const __m256i is_digit = _mm256_and_si256(
            _mm256_cmpeq_epi8(_mm256_max_epu8(bytes, lo), bytes),
            _mm256_cmpeq_epi8(_mm256_min_epu8(bytes, hi), bytes));
        const uint32_t mask = ~(uint32_t)_mm256_movemask_epi8(is_digit);
        if (mask != 0)
            return pos + (size_t)__builtin_ctz(mask);
        pos += 32;
    }
    return pos;
}
#elif !defined(JP_FORCE_SCALAR) && defined(__SSE2__)
static size_t digits_block_run(const unsigned char *in, size_t length) {
    size_t pos = 0;
    while (length - pos >= 16) {
        __m128i bytes;
        memcpy(&bytes, in + pos, sizeof(bytes));
        const __m128i lo = _mm_set1_epi8('0');
        const __m128i hi = _mm_set1_epi8('9');
        const __m128i is_digit = _mm_and_si128(
            _mm_cmpeq_epi8(_mm_max_epu8(bytes, lo), bytes),
            _mm_cmpeq_epi8(_mm_min_epu8(bytes, hi), bytes));
        const uint32_t mask = ~(uint32_t)_mm_movemask_epi8(is_digit);
        if (mask != 0)
            return pos + (size_t)__builtin_ctz(mask);
        pos += 16;
    }
    return pos;
}
#else
static size_t digits_block_run(const unsigned char *in, size_t length) {
    (void)in;
    (void)length;
    return 0;
}
#endif

static int digits(JpContext *ctx) {
    /* Digit runs average ~12 bytes on real payloads and are the majority of
     * value sites, so the per-byte grammar test is a large source of executed
     * branches. The block scan decides digit-ness for a whole 16/32-byte group
     * and the scalar loop below then finishes the remainder; grammar and cursor
     * semantics are unchanged. */
    const size_t start = ctx->pos;
    const size_t length = ctx->length;
    ctx->pos = start + digits_block_run(ctx->input + start, length - start);
    while (ctx->pos < length && ctx->input[ctx->pos] >= '0' && ctx->input[ctx->pos] <= '9')
        ++ctx->pos;
    return ctx->pos != start;
}

static int number(JpContext *ctx) {
    take(ctx, '-');
    if (!take(ctx, '0') && !digits(ctx))
        return jp_fail(ctx, JP_INVALID_JSON);
    if (take(ctx, '.') && !digits(ctx))
        return jp_fail(ctx, JP_INVALID_JSON);
    if (take(ctx, 'e') || take(ctx, 'E')) {
        if (!take(ctx, '+'))
            take(ctx, '-');
        if (!digits(ctx))
            return jp_fail(ctx, JP_INVALID_JSON);
    }
    return 1;
}

static int literal(JpContext *ctx, const char *expected, size_t size) {
    if (ctx->length - ctx->pos < size || memcmp(ctx->input + ctx->pos, expected, size) != 0)
        return jp_fail(ctx, JP_INVALID_JSON);
    ctx->pos += size;
    return 1;
}

static int value(JpContext *ctx, unsigned depth, JparserKind *kind);

static void record_hit(JpContext *ctx, uint32_t key, JparserKind kind, size_t start) {
    if (key == JP_NONE)
        return;
    if (ctx->required < ctx->capacity)
        ctx->hits[ctx->required] = (JparserHit){key, kind, start, ctx->pos - start};
    ++ctx->required;
    ctx->seen |= UINT64_C(1) << key;
    if (ctx->last_key != JP_NONE && key < ctx->last_key)
        ctx->monotone = 0;
    ctx->last_key = key;
}

#if !defined(JP_FORCE_SCALAR) && defined(__AVX2__)
/* Most payload strings are short and carry no escape: the first stop byte of
 * the first block is the closing quote. Answering that case at the call site
 * avoids the out-of-line call, its register saves and its constant broadcasts.
 * Anything else falls back to the full scanner from the opening quote. */
static inline int scan_string(JpContext *ctx, JpString *span) {
    const unsigned char *input = ctx->input;
    const size_t length = ctx->length;
    size_t pos = ctx->pos;
    if (pos >= length || input[pos] != '"') {
        ctx->pos = pos;
        return jp_fail(ctx, JP_INVALID_JSON);
    }
    const size_t begin = ++pos;
    if (length - pos >= 32) {
        __m256i bytes;
        memcpy(&bytes, input + pos, sizeof(bytes));
        const __m256i quote = _mm256_cmpeq_epi8(bytes, _mm256_set1_epi8('"'));
        const __m256i backslash = _mm256_cmpeq_epi8(bytes, _mm256_set1_epi8('\\'));
        const __m256i other = _mm256_cmpgt_epi8(_mm256_set1_epi8(0x20), bytes);
        const uint32_t m_quote = (uint32_t)_mm256_movemask_epi8(quote);
        const uint32_t m_escape = (uint32_t)_mm256_movemask_epi8(backslash);
        const uint32_t m_other = (uint32_t)_mm256_movemask_epi8(other);
        const uint32_t stops = m_quote | m_escape | m_other;
        if (stops != 0) {
            const unsigned k = (unsigned)__builtin_ctz(stops);
            const uint32_t bit = 1u << k;
            if ((m_quote & bit) != 0) {
                *span = (JpString){begin, (size_t)k, 0};
                ctx->pos = begin + (size_t)k + 1;
                return 1;
            }
        }
    }
    return jp_string(ctx, span);
}
#else
static inline int scan_string(JpContext *ctx, JpString *span) {
    return jp_string(ctx, span);
}
#endif

/* Compact payloads put the separator straight after the token, so the common
 * case is one bounds check and one compare. Only a mismatch pays the whitespace
 * walk, which keeps the documented lenient path intact. */
static inline int take_separator(JpContext *ctx, unsigned char expected) {
    const size_t pos = ctx->pos;
    if (pos < ctx->length && ctx->input[pos] == expected) {
        ctx->pos = pos + 1;
        return 1;
    }
    whitespace(ctx);
    return take(ctx, expected);
}

static int object(JpContext *ctx, unsigned depth) {
    ++ctx->pos;
    if (take_separator(ctx, '}'))
        return 1;
    for (;;) {
        JpString name;
        if (!scan_string(ctx, &name))
            return 0;
        const uint32_t key =
            depth == 1 ? jp_lookup(ctx->plan, ctx->input + name.offset, name.length, name.escaped)
                       : JP_NONE;
        if (!take_separator(ctx, ':'))
            return jp_fail(ctx, JP_INVALID_JSON);
        whitespace(ctx);
        const size_t start = ctx->pos;
        JparserKind kind;
        if (!value(ctx, depth, &kind))
            return 0;
        record_hit(ctx, key, kind, start);
        if (take_separator(ctx, '}'))
            return 1;
        if (!take_separator(ctx, ','))
            return jp_fail(ctx, JP_INVALID_JSON);
        whitespace(ctx);
    }
}

static int array(JpContext *ctx, unsigned depth) {
    ++ctx->pos;
    if (take_separator(ctx, ']'))
        return 1;
    for (;;) {
        JparserKind kind;
        if (!value(ctx, depth, &kind))
            return 0;
        if (take_separator(ctx, ']'))
            return 1;
        if (!take_separator(ctx, ','))
            return jp_fail(ctx, JP_INVALID_JSON);
        whitespace(ctx);
    }
}

static int value(JpContext *ctx, unsigned depth, JparserKind *kind) {
    if (ctx->pos == ctx->length)
        return jp_fail(ctx, JP_INVALID_JSON);
    switch (ctx->input[ctx->pos]) {
    case '"': {
        JpString span;
        *kind = JP_STRING;
        return scan_string(ctx, &span);
    }
    case '{':
        *kind = JP_OBJECT;
        if (depth == JP_MAX_DEPTH)
            return jp_fail(ctx, JP_DEPTH_LIMIT);
        return object(ctx, depth + 1);
    case '[':
        *kind = JP_ARRAY;
        if (depth == JP_MAX_DEPTH)
            return jp_fail(ctx, JP_DEPTH_LIMIT);
        return array(ctx, depth + 1);
    case 't':
        *kind = JP_TRUE;
        return literal(ctx, "true", 4);
    case 'f':
        *kind = JP_FALSE;
        return literal(ctx, "false", 5);
    case 'n':
        *kind = JP_NULL;
        return literal(ctx, "null", 4);
    default:
        *kind = JP_NUMBER;
        return number(ctx);
    }
}

JparserResult jparser_project(const JparserPlan *plan, const void *input, size_t length,
                              JparserHit *hits, size_t capacity) {
    JparserResult result = {0};
    if (plan == NULL || (input == NULL && length != 0) || (hits == NULL && capacity != 0)) {
        result.status = JP_ARGUMENT;
        return result;
    }
    JpContext ctx = {.input = input,
                     .length = length,
                     .plan = plan,
                     .hits = hits,
                     .capacity = capacity,
                     .last_key = JP_NONE,
                     .monotone = 1};
    whitespace(&ctx);
    if (ctx.pos == length) {
        jp_fail(&ctx, JP_INVALID_JSON);
    } else if (ctx.input[ctx.pos] != '{') {
        jp_fail(&ctx, JP_ROOT_NOT_OBJECT);
    } else if (object(&ctx, 1)) {
        whitespace(&ctx);
        if (ctx.pos != length)
            jp_fail(&ctx, JP_INVALID_JSON);
    }
    if (ctx.error != JP_OK) {
        result.status = ctx.error;
        result.error_offset = ctx.error_offset;
        return result;
    }
    result.required_capacity = ctx.required;
    if (ctx.required > capacity) {
        result.status = JP_OUTPUT_FULL;
        return result;
    }
    result.status = JP_OK;
    result.match_count = ctx.required;
    result.missing_mask = plan->all_keys & ~ctx.seen;
    result.monotone = ctx.monotone;
    return result;
}
