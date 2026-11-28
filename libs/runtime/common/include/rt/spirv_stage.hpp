// Bounded entry-point/stage check, not a replacement for SPIR-V semantic validation.
#pragma once
#include <stdint.h>
namespace rt {
inline bool spirv_entry_stage(const uint32_t* words, uint64_t bytes, const char* name,
                              uint32_t stage) {
    if (!words || !name || !*name || (reinterpret_cast<uint64_t>(words) & 3) || bytes < 20 ||
        (bytes & 3) || bytes > (4u << 20) || words[0] != 0x07230203 || !words[3] || words[4])
        return false;
    const uint64_t count = bytes / 4;
    bool found = false;
    for (uint64_t at = 5; at < count;) {
        const uint32_t n = words[at] >> 16, op = words[at] & 65535;
        if (!n || n > count - at)
            return false;
        if (op == 15) {
            if (n < 4)
                return false;
            const auto* text = reinterpret_cast<const char*>(words + at + 3);
            const uint64_t limit = (n - 3) * 4;
            uint64_t i = 0;
            while (i < limit && text[i])
                ++i;
            if (i == limit)
                return false;
            uint64_t j = 0;
            while (j < i && name[j] && name[j] == text[j])
                ++j;
            if (j == i && !name[j]) {
                const uint32_t model = words[at + 1];
                const uint32_t bit = model == 0 ? 1 : model == 4 ? 16 : model == 5 ? 32 : 0;
                if (found || bit != stage || !bit)
                    return false;
                found = true;
            }
        }
        at += n;
    }
    return found;
}
} // namespace rt
