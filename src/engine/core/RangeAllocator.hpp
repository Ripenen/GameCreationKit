#pragma once

#include <algorithm>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <vector>

namespace gck {

// First-fit coalescing linear range allocator for sub-allocating vertex/index pools.
class RangeAllocator final {
public:
    std::uint32_t Allocate(std::uint32_t count) {
        if (count == 0) {
            return 0;
        }
        for (auto it = free_.begin(); it != free_.end(); ++it) {
            if (it->count >= count) {
                const std::uint32_t offset = it->offset;
                if (it->count == count) {
                    free_.erase(it);
                } else {
                    it->offset += count;
                    it->count -= count;
                }
                return offset;
            }
        }
        if (count > std::numeric_limits<std::uint32_t>::max() - used_) {
            throw std::overflow_error("RangeAllocator capacity overflow");
        }
        const std::uint32_t offset = used_;
        used_ += count;
        return offset;
    }

    void Free(std::uint32_t offset, std::uint32_t count) {
        if (count == 0) {
            return;
        }
        if (count > used_ || offset > used_ - count) {
            return;
        }
        auto it = std::lower_bound(free_.begin(), free_.end(), offset,
            [](const FreeRange& range, std::uint32_t value) { return range.offset < value; });
        if (it != free_.begin()) {
            const auto prev = it - 1;
            if (prev->offset + prev->count > offset) {
                return;
            }
        }
        if (it != free_.end() && offset + count > it->offset) {
            return;
        }
        it = free_.insert(it, {offset, count});

        if (it != free_.begin()) {
            auto prev = it - 1;
            if (prev->offset + prev->count == it->offset) {
                prev->count += it->count;
                it = free_.erase(it) - 1;
            }
        }
        if (it + 1 != free_.end()) {
            auto next = it + 1;
            if (it->offset + it->count == next->offset) {
                it->count += next->count;
                free_.erase(next);
            }
        }
        if (!free_.empty() && free_.back().offset + free_.back().count == used_) {
            used_ = free_.back().offset;
            free_.pop_back();
        }
    }

    void Clear() noexcept {
        used_ = 0;
        free_.clear();
    }

    std::uint32_t HighWaterMark() const noexcept { return used_; }

private:
    struct FreeRange {
        std::uint32_t offset = 0;
        std::uint32_t count = 0;
    };

    std::uint32_t used_ = 0;
    std::vector<FreeRange> free_;
};

} // namespace gck
