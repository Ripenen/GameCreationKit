#include "core/ExtensionSet.hpp"

#include "core/StringHash.hpp"

#include <mutex>
#include <string>
#include <unordered_map>

namespace gck::detail {

std::size_t ResolveExtensionTypeId(const char* rawTypeName) noexcept {
    static std::mutex mutex;
    static std::unordered_map<std::string, std::size_t, TransparentStringHash, std::equal_to<>> ids;
    static std::size_t nextId = 1;

    if (!rawTypeName) {
        return 0;
    }

    try {
        const std::scoped_lock lock(mutex);
        if (const auto it = ids.find(std::string_view(rawTypeName)); it != ids.end()) {
            return it->second;
        }
        const std::size_t assigned = nextId++;
        ids.emplace(rawTypeName, assigned);
        return assigned;
    } catch (...) {
        return 0;
    }
}

} // namespace gck::detail
