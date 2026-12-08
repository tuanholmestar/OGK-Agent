#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace ogk::infrastructure {

struct MemoryRecord {
    std::int64_t memory_id;
    std::string content;
    std::vector<std::string> tags;
    std::int64_t created;
};

class MemoryStore {
public:
    virtual ~MemoryStore() = default;

    virtual MemoryRecord save(
        std::string_view content,
        const std::vector<std::string>& tags
    ) = 0;

    virtual std::vector<MemoryRecord> search(
        std::string_view query,
        std::size_t limit
    ) = 0;
};

class SQLiteMemoryStore final : public MemoryStore {
public:
    explicit SQLiteMemoryStore(const std::filesystem::path& database_path);
    ~SQLiteMemoryStore() override;

    MemoryRecord save(
        std::string_view content,
        const std::vector<std::string>& tags
    ) override;

    std::vector<MemoryRecord> search(
        std::string_view query,
        std::size_t limit
    ) override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace ogk::infrastructure
