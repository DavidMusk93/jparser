#include "simdjson_reference.h"

#include "simdjson.h"

#include <memory>
#include <string>
#include <string_view>
#include <vector>

struct JpBenchSimdjson {
    simdjson::dom::parser validator;
    simdjson::ondemand::parser projector;
    std::vector<std::string> keys;
};

extern "C" JpBenchSimdjson *jpbCreateReference(const JparserKey *keys, size_t count) {
    if (count > JP_MAX_KEYS || (count != 0 && keys == nullptr))
        return nullptr;
    try {
        auto reference = std::make_unique<JpBenchSimdjson>();
        for (size_t index = 0; index < count; ++index) {
            if (keys[index].length == 0)
                reference->keys.emplace_back();
            else if (keys[index].bytes != nullptr)
                reference->keys.emplace_back(reinterpret_cast<const char *>(keys[index].bytes),
                                             keys[index].length);
            else
                return nullptr;
        }
        return reference.release();
    } catch (const std::bad_alloc &) {
        return nullptr;
    }
}

extern "C" void jpbDestroyReference(JpBenchSimdjson *reference) {
    delete reference;
}

extern "C" const char *jpbReferenceBackend(void) {
    static const std::string kBackend = simdjson::get_active_implementation()->name();
    return kBackend.c_str();
}

extern "C" void jpbResetReference(JpBenchSimdjson *reference) {
    if (reference != nullptr) {
        reference->validator = simdjson::dom::parser{};
        reference->projector = simdjson::ondemand::parser{};
    }
}

extern "C" size_t jpbReferenceCapacity(const JpBenchSimdjson *reference) {
    if (reference == nullptr)
        return 0;
    return reference->validator.capacity() + reference->projector.capacity();
}

static JparserKind rawKind(std::string_view raw) {
    switch (raw.front()) {
    case '"':
        return JP_STRING;
    case '{':
        return JP_OBJECT;
    case '[':
        return JP_ARRAY;
    case 't':
        return JP_TRUE;
    case 'f':
        return JP_FALSE;
    case 'n':
        return JP_NULL;
    default:
        return JP_NUMBER;
    }
}

static JparserResult failedResult(JparserStatus status) {
    JparserResult result{};
    result.status = status;
    return result;
}

extern "C" JparserResult jpbProjectReference(JpBenchSimdjson *reference, const char *input,
                                             size_t length, size_t available, JparserHit *hits,
                                             size_t capacity) {
    if (reference == nullptr || input == nullptr || available < length ||
        available - length < simdjson::SIMDJSON_PADDING || (capacity != 0 && hits == nullptr))
        return failedResult(JP_ARGUMENT);
    try {
        simdjson::dom::element validated;
        if (reference->validator.parse(input, length, false).get(validated))
            return failedResult(JP_INVALID_JSON);
        if (!validated.is_object())
            return failedResult(JP_ROOT_NOT_OBJECT);
        auto document =
            reference->projector.iterate(simdjson::padded_string_view(input, length, available));
        JparserResult result{};
        result.monotone = 1;
        uint64_t seen = 0;
        uint32_t last_key = UINT32_MAX;
        for (auto field : document.get_object()) {
            const auto kName = field.unescaped_key().value();
            uint32_t key = JP_MAX_KEYS;
            for (size_t index = 0; index < reference->keys.size(); ++index) {
                if (kName == reference->keys[index]) {
                    key = static_cast<uint32_t>(index);
                    break;
                }
            }
            if (key == JP_MAX_KEYS)
                continue;
            auto raw = field.value().raw_json().value();
            while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t' || raw.back() == '\r' ||
                                    raw.back() == '\n'))
                raw.remove_suffix(1);
            if (raw.empty())
                return failedResult(JP_INVALID_JSON);
            if (result.required_capacity < capacity)
                hits[result.required_capacity] = JparserHit{
                    key, rawKind(raw), static_cast<size_t>(raw.data() - input), raw.size()};
            ++result.required_capacity;
            seen |= UINT64_C(1) << key;
            if (last_key != UINT32_MAX && key < last_key)
                result.monotone = 0;
            last_key = key;
        }
        if (result.required_capacity > capacity) {
            result.status = JP_OUTPUT_FULL;
            return result;
        }
        const auto kCount = reference->keys.size();
        result.missing_mask = (kCount == 64 ? UINT64_MAX : (UINT64_C(1) << kCount) - 1) & ~seen;
        result.match_count = result.required_capacity;
        return result;
    } catch (const simdjson::simdjson_error &) {
        return failedResult(JP_INVALID_JSON);
    } catch (const std::bad_alloc &) {
        return failedResult(JP_NO_MEMORY);
    }
}
