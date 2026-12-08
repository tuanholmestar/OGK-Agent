#pragma once

#include <ogk/infrastructure/memory_store.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace ogk::infrastructure::testing {

class MockMemoryStore final : public MemoryStore {
public:
    enum class Failure {
        None,
        Unavailable,
        Other
    };

    MemoryRecord save(
        std::string_view content,
        const std::vector<std::string>& tags
    ) override
    {
        ++save_calls;
        last_saved_content = std::string(content);
        last_saved_tags = tags;
        throw_if_configured(save_failure);

        MemoryRecord record{
            next_memory_id++,
            last_saved_content,
            tags,
            1'735'689'600
        };
        saved_records.push_back(record);
        return record;
    }

    std::vector<MemoryRecord> search(
        std::string_view query,
        std::size_t limit
    ) override
    {
        ++search_calls;
        last_query = std::string(query);
        last_limit = limit;
        throw_if_configured(search_failure);
        const auto result_count = std::min(limit, search_records.size());
        return {
            search_records.begin(),
            search_records.begin() +
                static_cast<std::ptrdiff_t>(result_count)
        };
    }

    std::size_t save_calls = 0;
    std::size_t search_calls = 0;
    Failure save_failure = Failure::None;
    Failure search_failure = Failure::None;
    std::string last_saved_content;
    std::vector<std::string> last_saved_tags;
    std::string last_query;
    std::size_t last_limit = 0;
    std::vector<MemoryRecord> saved_records;
    std::vector<MemoryRecord> search_records;

private:
    static void throw_if_configured(Failure failure)
    {
        switch (failure) {
        case Failure::None:
            return;
        case Failure::Unavailable:
            throw std::runtime_error("simulated storage unavailable");
        case Failure::Other:
            throw std::length_error("simulated storage failure");
        }
    }

    std::int64_t next_memory_id = 1;
};

} // namespace ogk::infrastructure::testing
