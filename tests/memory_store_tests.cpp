#include <ogk/infrastructure/memory_store.hpp>
#include <ogk/tools/memory_tool.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

using namespace ogk::infrastructure;

namespace {

void check(bool condition, const std::string& message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void run_test(
    const std::string& name,
    const std::function<void()>& test,
    int& passed,
    int& failed
) {
    try {
        test();
        std::cout << "[PASS] " << name << '\n';
        ++passed;
    } catch (const std::exception& error) {
        std::cout << "[FAIL] " << name << " - " << error.what() << '\n';
        ++failed;
    } catch (...) {
        std::cout << "[FAIL] " << name << " - non-standard exception\n";
        ++failed;
    }
}

class TemporaryDirectory {
public:
    TemporaryDirectory()
    {
        const auto unique_part = std::chrono::steady_clock::now()
            .time_since_epoch()
            .count();
        path_ = std::filesystem::temp_directory_path() /
            ("ogk-memory-store-" + std::to_string(unique_part));
        std::filesystem::create_directories(path_);
    }

    ~TemporaryDirectory()
    {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }

    [[nodiscard]] std::filesystem::path database_path() const
    {
        return path_ / "memory.sqlite";
    }

    [[nodiscard]] std::filesystem::path path() const
    {
        return path_;
    }

private:
    std::filesystem::path path_;
};

} // namespace

int main()
{
    int passed = 0;
    int failed = 0;

    run_test("save and read memory with exact tags", []()
    {
        TemporaryDirectory directory;
        SQLiteMemoryStore store(directory.database_path());
        const std::vector<std::string> tags{
            "work",
            "",
            std::string("with\0nul", 8),
            "work"
        };

        const MemoryRecord saved = store.save("remember this", tags);
        const auto found = store.search("member this", 10);

        check(found.size() == 1, "Expected one matching memory");
        check(found[0].memory_id == saved.memory_id, "Memory id changed");
        check(found[0].content == "remember this", "Memory content changed");
        check(found[0].tags == tags, "Memory tags were not preserved exactly");
        check(
            found[0].created == saved.created,
            "Memory timestamp changed"
        );
        check(
            saved.created > 0,
            "Memory timestamp should be Unix seconds"
        );
    }, passed, failed);

    run_test("memory persists after reopening database", []()
    {
        TemporaryDirectory directory;
        std::int64_t saved_id = 0;
        {
            SQLiteMemoryStore store(directory.database_path());
            saved_id = store.save("persistent entry", {"archive"}).memory_id;
        }

        SQLiteMemoryStore reopened(directory.database_path());
        const auto found = reopened.search("persistent", 10);
        check(
            found.size() == 1 && found[0].memory_id == saved_id,
            "Memory did not persist across database reopen"
        );
        check(found[0].tags == std::vector<std::string>{"archive"},
            "Persisted tags were not restored");
    }, passed, failed);

    run_test("search uses substring and literal LIKE characters", []()
    {
        TemporaryDirectory directory;
        SQLiteMemoryStore store(directory.database_path());
        store.save("a useful needle here", {});
        store.save("100% complete", {});
        store.save("100x complete", {});
        store.save("under_score", {});
        store.save("underXscore", {});

        check(
            store.search("needle", 10).size() == 1,
            "Substring search failed"
        );
        const auto percent_matches = store.search("%", 10);
        check(
            percent_matches.size() == 1 &&
                percent_matches[0].content == "100% complete",
            "Percent character was not treated literally"
        );
        const auto underscore_matches = store.search("_", 10);
        check(
            underscore_matches.size() == 1 &&
                underscore_matches[0].content == "under_score",
            "Underscore character was not treated literally"
        );
    }, passed, failed);

    run_test("search ordering and limit are deterministic", []()
    {
        TemporaryDirectory directory;
        SQLiteMemoryStore store(directory.database_path());
        const auto first = store.save("first", {});
        const auto second = store.save("second", {});
        const auto third = store.save("third", {});
        const auto records = store.search("", 10);

        check(records.size() == 3, "Empty query should match all records");
        std::vector<MemoryRecord> expected{first, second, third};
        std::sort(expected.begin(), expected.end(),
            [](const MemoryRecord& left, const MemoryRecord& right) {
                if (left.created != right.created) {
                    return left.created > right.created;
                }
                return left.memory_id > right.memory_id;
            });
        for (std::size_t index = 0; index < expected.size(); ++index) {
            check(
                records[index].memory_id == expected[index].memory_id,
                "Memory search order does not match created/id descending"
            );
        }

        const auto limited = store.search("", 2);
        check(limited.size() == 2, "Search limit was not applied");
        check(
            store.search("", 0).empty(),
            "Zero limit should return no records"
        );
    }, passed, failed);

    run_test("duplicate memory content is retained", []()
    {
        TemporaryDirectory directory;
        SQLiteMemoryStore store(directory.database_path());
        const auto first = store.save("duplicate", {"one"});
        const auto second = store.save("duplicate", {"two"});
        const auto found = store.search("duplicate", 10);

        check(first.memory_id != second.memory_id,
            "Duplicate records should have distinct identifiers");
        check(found.size() == 2, "Duplicate content was discarded");
    }, passed, failed);

    run_test("MemoryTools round-trip records through SQLiteMemoryStore", []()
    {
        TemporaryDirectory directory;
        SQLiteMemoryStore store(directory.database_path());
        ogk::tools::MemorySaveTool save_tool(store);
        ogk::tools::MemorySearchTool search_tool(store);

        const auto first_result = save_tool.execute({
            {"content", "first matching memory"},
            {"tags", nlohmann::json::array({"topic", "first"})}
        });
        const auto second_result = save_tool.execute({
            {"content", "second matching memory"},
            {"tags", nlohmann::json::array({"topic", "second"})}
        });
        const nlohmann::json first = first_result.data();
        const nlohmann::json second = second_result.data();
        const auto search = search_tool.execute({
            {"query", "matching"},
            {"limit", 50}
        });

        check(
            first_result.success() &&
                second_result.success() &&
                first["memory_id"].is_number_integer() &&
                first["created"].is_number_integer() &&
                second["memory_id"].is_number_integer() &&
                search.success() &&
                search.data()["results"].size() == 2,
            "MemoryTools should save and retrieve multiple SQLite records"
        );

        bool first_restored = false;
        bool second_restored = false;
        for (const nlohmann::json& record : search.data()["results"]) {
            if (record["memory_id"] == first["memory_id"]) {
                first_restored =
                    record["content"] == "first matching memory" &&
                    record["tags"] ==
                        nlohmann::json::array({"topic", "first"}) &&
                    record["created"] == first["created"];
            }
            if (record["memory_id"] == second["memory_id"]) {
                second_restored =
                    record["content"] == "second matching memory" &&
                    record["tags"] ==
                        nlohmann::json::array({"topic", "second"}) &&
                    record["created"] == second["created"];
            }
        }
        check(
            first_restored && second_restored,
            "MemoryTools should preserve content, tags, IDs, and timestamps"
        );
    }, passed, failed);

    run_test("database open failure is reported", []()
    {
        TemporaryDirectory directory;
        const auto invalid_path = directory.path() / "missing" / "memory.sqlite";
        bool threw = false;
        try {
            SQLiteMemoryStore store(invalid_path);
        } catch (const std::exception&) {
            threw = true;
        }
        check(threw, "Invalid database path should report an error");
    }, passed, failed);

    std::cout << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
