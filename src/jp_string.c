#include "jp_internal.h"

#include <string.h>
#if !defined(JP_FORCE_SCALAR) && defined(__AVX2__)
#include <immintrin.h>
#elif !defined(JP_FORCE_SCALAR) && defined(__SSE2__)
#include <emmintrin.h>
#endif

const char *jparser_scan_backend(void) {
#if !defined(JP_FORCE_SCALAR) && defined(__AVX2__)
    return "avx2";
#elif !defined(JP_FORCE_SCALAR) && defined(__SSE2__)
    return "sse2";
#else
    return "scalar";
#endif
}

size_t jp_utf8_width(const unsigned char *text, size_t available) {
    if (available == 0)
        return 0;
    const unsigned char lead = text[0];
    if (lead < 0x80)
        return 1;
    size_t width;
    uint32_t cp;
    if (lead >= 0xc2 && lead <= 0xdf) {
        width = 2;
        cp = lead & 0x1f;
    } else if (lead >= 0xe0 && lead <= 0xef) {
        width = 3;
        cp = lead & 0x0f;
    } else if (lead >= 0xf0 && lead <= 0xf4) {
        width = 4;
        cp = lead & 7;
    } else {
        return 0;
    }
    if (available < width)
        return 0;
    for (size_t i = 1; i < width; ++i) {
        if ((text[i] & 0xc0) != 0x80)
            return 0;
        cp = (cp << 6) | (text[i] & 63);
    }
    if ((width == 3 && cp < 0x800) || (width == 4 && cp < 0x10000) || cp > 0x10ffff ||
        (cp >= 0xd800 && cp <= 0xdfff))
        return 0;
    return width;
}

#if defined(JP_UTF8_DFA)
/* Shift-DFA UTF-8 validation (orlp.net "A Better UTF-8 Automaton", 2026-11-29,
 * after Per Vognsen's shift-DFA and Dougall Johnson's 32-bit packing idea).
 *
 * Each entry in kUtf8Dfa is the transition function for one input byte class,
 * packed so that `kUtf8Dfa[byte] >> state` yields the next state: the table is
 * transposed (symbol -> (state -> state)) instead of indexed by (state, symbol),
 * which keeps the lookup off the dependency chain and the whole transition in one
 * register. States are 0..31 where ACC = 2 and SYNC = 16; the other 20 values are
 * error states that only ever transition to error states, so validity is one shift
 * into a bit vector.
 *
 * The automaton is deliberately not minimal: keeping separate states for each
 * consumed byte of a partial codepoint makes `partial()` a table lookup, which is
 * what lets an error report the index of the codepoint that started it. */
enum { kUtf8Accept = 2, kUtf8Sync = 16 };

static const uint32_t kUtf8Dfa[256] = {
    [0x00 ... 0x7f] = 0xcae2bb8a, [0x80 ... 0x8f] = 0xaef05f22, [0x90 ... 0x9f] = 0xbff05f22,
    [0xa0 ... 0xbf] = 0xbf905f22, [0xc0 ... 0xc1] = 0xc6318cbb, [0xc2 ... 0xdf] = 0xcb8dc637,
    [0xe0] = 0xc6565dd9,          [0xe1 ... 0xec] = 0xc8c7771d, [0xed] = 0xc63318cc,
    [0xee ... 0xef] = 0xc8c7771d, [0xf0] = 0xcbbaeeeb,          [0xf1 ... 0xf3] = 0xc8c97725,
    [0xf4] = 0xc6546551,          [0xf5 ... 0xff] = 0xc6318cbb,
};

static int utf8_state_error(uint32_t state) {
    return !((UINT32_C(0x4459a285) >> (state & 31)) & 1);
}

/* Bytes of the current partial codepoint already consumed by `state`. */
static size_t utf8_state_partial(uint32_t state) {
    return (size_t)((UINT32_C(0x92283845) >> ((state + 12) & 31)) & 3);
}

/* Validate the codepoints starting at `text` (whose first byte has the high bit
 * set) and return how many bytes they occupy. One pass, stopping as soon as the
 * automaton returns to ACC, so an isolated non-ASCII codepoint costs exactly its
 * own bytes: pre-scanning for the end of the high-byte run doubled the work at low
 * density and measured 2.4% slower than the per-codepoint decoder it replaced.
 *
 * On error `*error_at` is the offset of the first byte of the offending codepoint,
 * which is what jp_utf8_width reported and what the differential harness asserts. */
/* Kept out of line deliberately: inlined into the string scan it grew the hot
 * loop enough to cost 2.2% on an all-ASCII corpus, where this code never runs. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
static size_t
utf8_advance(const unsigned char *text, size_t available, size_t *error_at) {
    uint32_t state = kUtf8Accept;
    size_t index = 0;
    while (index < available) {
        /* The shifted word is not normalised: only its low five bits are the state,
         * so every comparison needs the mask. Skipping it here made each finished
         * codepoint look unfinished and the very next ASCII byte an error. */
        const uint32_t kNext = (kUtf8Dfa[text[index]] >> (state & 31)) & 31;
        if (utf8_state_error(kNext)) {
            *error_at = index - utf8_state_partial(state);
            return 0;
        }
        state = kNext;
        index += 1;
        if (state == kUtf8Accept)
            return index; /* a complete codepoint just ended */
    }
    /* Input ended inside a codepoint. */
    *error_at = index - utf8_state_partial(state);
    return 0;
}

#endif /* JP_UTF8_DFA */

static int hex4(const unsigned char *text, uint32_t *value) {
    uint32_t result = 0;
    for (unsigned i = 0; i < 4; ++i) {
        const unsigned char byte = text[i];
        unsigned digit;
        if (byte >= '0' && byte <= '9')
            digit = byte - '0';
        else if (byte >= 'a' && byte <= 'f')
            digit = byte - 'a' + 10;
        else if (byte >= 'A' && byte <= 'F')
            digit = byte - 'A' + 10;
        else
            return 0;
        result = (result << 4) | digit;
    }
    *value = result;
    return 1;
}

size_t jp_escape(const unsigned char *text, size_t available, uint32_t *codepoint) {
    if (available < 2 || text[0] != '\\')
        return 0;
    switch (text[1]) {
    case '"':
    case '\\':
    case '/':
        *codepoint = text[1];
        return 2;
    case 'b':
        *codepoint = 8;
        return 2;
    case 'f':
        *codepoint = 12;
        return 2;
    case 'n':
        *codepoint = 10;
        return 2;
    case 'r':
        *codepoint = 13;
        return 2;
    case 't':
        *codepoint = 9;
        return 2;
    case 'u':
        break;
    default:
        return 0;
    }
    uint32_t first;
    if (available < 6 || !hex4(text + 2, &first))
        return 0;
    if (first >= 0xdc00 && first <= 0xdfff)
        return 0;
    if (first < 0xd800 || first > 0xdbff) {
        *codepoint = first;
        return 6;
    }
    uint32_t second;
    if (available < 12 || text[6] != '\\' || text[7] != 'u' || !hex4(text + 8, &second) ||
        second < 0xdc00 || second > 0xdfff)
        return 0;
    *codepoint = 0x10000 + ((first - 0xd800) << 10) + second - 0xdc00;
    return 12;
}

static const unsigned char kSimpleEscapeClass[256] = {
    ['"'] = 1, ['\\'] = 1, ['/'] = 1, ['b'] = 1, ['f'] = 1, ['n'] = 1, ['r'] = 1, ['t'] = 1};

#if !defined(JP_FORCE_SCALAR) && defined(__AVX2__)
#define JP_STRING_BLOCK 64u
#elif !defined(JP_FORCE_SCALAR) && defined(__SSE2__)
#define JP_STRING_BLOCK 16u
#else
/* No vector scan: the block path stays dormant and the scalar finder runs. */
#define JP_STRING_BLOCK 32u
#endif

static size_t jp_scalar_stop(const unsigned char *text, size_t pos, size_t length) {
    while (pos < length) {
        const unsigned char byte = text[pos];
        if (byte == '"' || byte == '\\' || byte < 0x20 || byte >= 0x80)
            break;
        ++pos;
    }
    return pos;
}

int jp_string(JpContext *ctx, JpString *span) {
    const unsigned char *input = ctx->input;
    const size_t kLength = ctx->length;
    size_t pos = ctx->pos;
    /* jp_fail reads ctx->pos, so publish the local cursor at every exit. */
    if (pos == kLength || input[pos] != '"') {
        ctx->pos = pos;
        return jp_fail(ctx, JP_INVALID_JSON);
    }
    const size_t kBegin = ++pos;
    int escaped = 0;
    /* One loaded block serves every stop byte it contains. Without this, an
     * escape restarts the scan and reloads a fresh block to advance the few
     * bytes between two escapes; escaped payloads carry most of the bytes. */
    size_t block = pos;
    int have_block = 0;
    uint64_t m_quote = 0, m_backslash = 0, m_other = 0;

    for (;;) {
        if (pos >= kLength) {
            ctx->pos = pos;
            return jp_fail(ctx, JP_INVALID_JSON);
        }
        if (have_block && pos - block < JP_STRING_BLOCK) {
            /* still inside the loaded block */
        } else if (kLength - pos >= JP_STRING_BLOCK) {
#if !defined(JP_FORCE_SCALAR) && defined(__AVX2__)
            /* Two 32-byte halves form one 64-byte block: an escape-dense payload
             * has a stop every ~15 bytes, so the second half usually reuses the
             * masks this load already produced. */
            __m256i lo, hi;
            memcpy(&lo, input + pos, sizeof(lo));
            memcpy(&hi, input + pos + 32, sizeof(hi));
            const __m256i q0 = _mm256_cmpeq_epi8(lo, _mm256_set1_epi8('"'));
            const __m256i q1 = _mm256_cmpeq_epi8(hi, _mm256_set1_epi8('"'));
            const __m256i b0 = _mm256_cmpeq_epi8(lo, _mm256_set1_epi8('\\'));
            const __m256i b1 = _mm256_cmpeq_epi8(hi, _mm256_set1_epi8('\\'));
            const __m256i o0 = _mm256_cmpgt_epi8(_mm256_set1_epi8(0x20), lo);
            const __m256i o1 = _mm256_cmpgt_epi8(_mm256_set1_epi8(0x20), hi);
            m_quote = (uint64_t)(uint32_t)_mm256_movemask_epi8(q0) |
                      ((uint64_t)(uint32_t)_mm256_movemask_epi8(q1) << 32);
            m_backslash = (uint64_t)(uint32_t)_mm256_movemask_epi8(b0) |
                          ((uint64_t)(uint32_t)_mm256_movemask_epi8(b1) << 32);
            m_other = (uint64_t)(uint32_t)_mm256_movemask_epi8(o0) |
                      ((uint64_t)(uint32_t)_mm256_movemask_epi8(o1) << 32);
            block = pos;
            have_block = 1;
#elif !defined(JP_FORCE_SCALAR) && defined(__SSE2__)
            __m128i bytes;
            memcpy(&bytes, input + pos, sizeof(bytes));
            const __m128i q = _mm_cmpeq_epi8(bytes, _mm_set1_epi8('"'));
            const __m128i b = _mm_cmpeq_epi8(bytes, _mm_set1_epi8('\\'));
            const __m128i o = _mm_cmpgt_epi8(_mm_set1_epi8(0x20), bytes);
            m_quote = (uint32_t)_mm_movemask_epi8(q);
            m_backslash = (uint32_t)_mm_movemask_epi8(b);
            m_other = (uint32_t)_mm_movemask_epi8(o);
            block = pos;
            have_block = 1;
#else
            have_block = 0;
#endif
        } else {
            have_block = 0;
        }

        if (have_block && pos == block) {
            /* Bulk path. When a fresh block holds no control or high byte, every
             * backslash is followed by '"' or '\\', and no backslash sits in its
             * last byte, then every escape in the block is a simple two-byte
             * escape that cannot straddle the boundary. The terminating quote is
             * then the first quote with an even backslash-run parity, which is a
             * mask computation instead of one branch per escape. Anything else
             * falls through to the per-stop loop unchanged. */
            const uint64_t kLast = UINT64_C(1) << (JP_STRING_BLOCK - 1);
            const uint64_t kFull =
                (JP_STRING_BLOCK >= 64) ? ~UINT64_C(0) : ((UINT64_C(1) << JP_STRING_BLOCK) - 1);
            if (m_other == 0 && (m_backslash & kLast) == 0 &&
                (((m_backslash << 1) & ~(m_quote | m_backslash)) & kFull) == 0) {
                const uint64_t b1 = m_backslash << 1;
                const uint64_t b2 = m_backslash << 2;
                const uint64_t b3 = m_backslash << 3;
                const uint64_t term = m_quote & ((~b1) | (b2 & ~b3)) & kFull;
                if (term != 0) {
                    const size_t kq = (size_t)__builtin_ctzll(term);
                    if ((m_backslash & (term - 1)) != 0)
                        escaped = 1;
                    *span = (JpString){kBegin, block + kq - kBegin, escaped};
                    ctx->pos = block + kq + 1;
                    return 1;
                }
                if (m_backslash != 0)
                    escaped = 1;
                pos = block + JP_STRING_BLOCK;
                continue;
            }
        }

        size_t stop;
        unsigned kind; /* 0 quote, 1 backslash, 2 other */
        if (have_block) {
            const size_t off = pos - block;
            const uint64_t rest = (m_quote | m_backslash | m_other) >> off;
            if (rest == 0) {
                pos = block + JP_STRING_BLOCK;
                continue;
            }
            const size_t k = (size_t)__builtin_ctzll(rest);
            stop = pos + k;
            const uint64_t bit = UINT64_C(1) << (off + k);
            kind = (m_backslash & bit) != 0 ? 1u : ((m_quote & bit) != 0 ? 0u : 2u);
        } else {
            pos = jp_scalar_stop(input, pos, kLength);
            if (pos >= kLength) {
                ctx->pos = pos;
                return jp_fail(ctx, JP_INVALID_JSON);
            }
            stop = pos;
            const unsigned char byte = input[stop];
            kind = byte == '"' ? 0u : (byte == '\\' ? 1u : 2u);
        }

        if (kind == 0) {
            *span = (JpString){kBegin, stop - kBegin, escaped};
            ctx->pos = stop + 1;
            return 1;
        }
        if (kind == 1) {
            escaped = 1;
            uint32_t cp;
            const size_t kWidth = kLength - stop >= 2 && kSimpleEscapeClass[input[stop + 1]]
                                      ? 2
                                      : jp_escape(input + stop, kLength - stop, &cp);
            if (kWidth == 0) {
                ctx->pos = stop;
                return jp_fail(ctx, JP_INVALID_JSON);
            }
            pos = stop + kWidth;
            continue;
        }
        if (input[stop] >= 0x80) {
#if defined(JP_UTF8_DFA)
            /* One state-machine pass per codepoint instead of the width decoder.
             * Measured neutral on production-derived corpora (0-0.12% non-ASCII) and
             * 3.9-13.4% faster once 3.7-18.9% of the bytes are non-ASCII, so it is
             * opt-in rather than the default path. */
            size_t error_at = 0;
            const size_t kAccepted = utf8_advance(input + stop, kLength - stop, &error_at);
            if (kAccepted == 0) {
                ctx->pos = stop + error_at;
                return jp_fail(ctx, JP_INVALID_UTF8);
            }
            pos = stop + kAccepted;
#else
            const size_t kWidth = jp_utf8_width(input + stop, kLength - stop);
            if (kWidth == 0) {
                ctx->pos = stop;
                return jp_fail(ctx, JP_INVALID_UTF8);
            }
            pos = stop + kWidth;
#endif
            continue;
        }
        ctx->pos = stop;
        return jp_fail(ctx, JP_INVALID_JSON);
    }
}
