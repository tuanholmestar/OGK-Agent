#include <ogk/infrastructure/memory_store.hpp>

#include <sqlite3.h>

#include <chrono>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

namespace ogk::infrastructure {
namespace {

[[noreturn]] void throw_sqlite_error(
    sqlite3* database,
    int result,
    const char* operation
) {
    const char* detail = database == nullptr
        ? sqlite3_errstr(result)
        : sqlite3_errmsg(database);
    throw std::runtime_error(
        std::string(operation) + ": " + (detail == nullptr ? "SQLite error" : detail)
    );
}

void check_sqlite(
    sqlite3* database,
    int result,
    const char* operation
) {
    if (result != SQLITE_OK) {
        throw_sqlite_error(database, result, operation);
    }
}

void execute_sql(sqlite3* database, const char* sql, const char* operation)
{
    char* error_message = nullptr;
    const int result = sqlite3_exec(database, sql, nullptr, nullptr, &error_message);
    if (result != SQLITE_OK) {
        const std::string detail = error_message == nullptr
            ? sqlite3_errmsg(database)
            : error_message;
        sqlite3_free(error_message);
        throw std::runtime_error(std::string(operation) + ": " + detail);
    }
}

class DatabaseHandle {
public:
    DatabaseHandle() = default;
    explicit DatabaseHandle(sqlite3* database) noexcept
        : database_(database) {}

    ~DatabaseHandle() {
        reset();
    }

    DatabaseHandle(const DatabaseHandle&) = delete;
    DatabaseHandle& operator=(const DatabaseHandle&) = delete;

    DatabaseHandle(DatabaseHandle&& other) noexcept
        : database_(std::exchange(other.database_, nullptr)) {}

    DatabaseHandle& operator=(DatabaseHandle&& other) noexcept {
        if (this != &other) {
            reset();
            database_ = std::exchange(other.database_, nullptr);
        }
        return *this;
    }

    [[nodiscard]] sqlite3* get() const noexcept {
        return database_;
    }

    void reset(sqlite3* database = nullptr) noexcept {
        if (database_ != nullptr) {
            sqlite3_close_v2(database_);
        }
        database_ = database;
    }

private:
    sqlite3* database_ = nullptr;
};

class Statement {
public:
    Statement(sqlite3* database, const char* sql, const char* operation)
        : database_(database) {
        const int result = sqlite3_prepare_v2(
            database_,
            sql,
            -1,
            &statement_,
            nullptr
        );
        if (result != SQLITE_OK) {
            if (statement_ != nullptr) {
                sqlite3_finalize(statement_);
                statement_ = nullptr;
            }
            throw_sqlite_error(database_, result, operation);
        }
    }

    ~Statement() {
        if (statement_ != nullptr) {
            sqlite3_finalize(statement_);
        }
    }

    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;

    [[nodiscard]] sqlite3_stmt* get() const noexcept {
        return statement_;
    }

    void reset(const char* operation) {
        check_sqlite(database_, sqlite3_reset(statement_), operation);
        check_sqlite(
            database_,
            sqlite3_clear_bindings(statement_),
            operation
        );
    }

private:
    sqlite3* database_;
    sqlite3_stmt* statement_ = nullptr;
};

class Transaction {
public:
    explicit Transaction(sqlite3* database)
        : database_(database) {
        execute_sql(database_, "BEGIN IMMEDIATE", "Unable to begin transaction");
    }

    ~Transaction() {
        if (active_) {
            sqlite3_exec(database_, "ROLLBACK", nullptr, nullptr, nullptr);
        }
    }

    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;

    void commit() {
        execute_sql(database_, "COMMIT", "Unable to commit transaction");
        active_ = false;
    }

private:
    sqlite3* database_;
    bool active_ = true;
};

[[nodiscard]] std::string path_as_utf8(
    const std::filesystem::path& path
) {
    const std::u8string value = path.u8string();
    return std::string(
        reinterpret_cast<const char*>(value.data()),
        value.size()
    );
}

void bind_text(
    sqlite3* database,
    sqlite3_stmt* statement,
    int index,
    std::string_view value,
    const char* operation
) {
    if (value.size() > std::numeric_limits<sqlite3_uint64>::max()) {
        throw std::length_error("SQLite text value is too large");
    }
    const char* data = value.empty() ? "" : value.data();
    check_sqlite(
        database,
        sqlite3_bind_text64(
            statement,
            index,
            data,
            static_cast<sqlite3_uint64>(value.size()),
            SQLITE_TRANSIENT,
            SQLITE_UTF8
        ),
        operation
    );
}

[[nodiscard]] std::string column_text(
    sqlite3_stmt* statement,
    int index,
    const char* operation
) {
    if (sqlite3_column_type(statement, index) != SQLITE_TEXT) {
        throw std::runtime_error(
            std::string("Invalid SQLite value for ") + operation
        );
    }
    const auto* data = sqlite3_column_text(statement, index);
    const int size = sqlite3_column_bytes(statement, index);
    if (data == nullptr && size != 0) {
        throw std::runtime_error(
            std::string("Unable to read SQLite value for ") + operation
        );
    }
    const char* text = data == nullptr
        ? ""
        : reinterpret_cast<const char*>(data);
    return std::string(text, static_cast<std::size_t>(size));
}

[[nodiscard]] std::string make_like_pattern(std::string_view query)
{
    std::string pattern;
    pattern.reserve(query.size() + 2);
    pattern.push_back('%');
    for (const char character : query) {
        if (character == '!' || character == '%' || character == '_') {
            pattern.push_back('!');
        }
        pattern.push_back(character);
    }
    pattern.push_back('%');
    return pattern;
}

} // namespace

struct SQLiteMemoryStore::Impl {
    DatabaseHandle database;
};

SQLiteMemoryStore::SQLiteMemoryStore(
    const std::filesystem::path& database_path
) : impl_(std::make_unique<Impl>()) {
    const std::string filename = path_as_utf8(database_path);
    if (
        filename.empty() ||
        filename.find('\0') != std::string::npos
    ) {
        throw std::invalid_argument("SQLite database path must be non-empty");
    }

    sqlite3* database = nullptr;
    const int result = sqlite3_open_v2(
        filename.c_str(),
        &database,
        SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE,
        nullptr
    );
    impl_->database.reset(database);
    if (result != SQLITE_OK) {
        throw_sqlite_error(database, result, "Unable to open SQLite database");
    }

    execute_sql(
        database,
        "PRAGMA foreign_keys = ON",
        "Unable to enable SQLite foreign keys"
    );
    execute_sql(
        database,
        "CREATE TABLE IF NOT EXISTS memories ("
        "memory_id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "content TEXT NOT NULL,"
        "created INTEGER NOT NULL"
        ")",
        "Unable to initialize memories table"
    );
    execute_sql(
        database,
        "CREATE TABLE IF NOT EXISTS memory_tags ("
        "memory_id INTEGER NOT NULL REFERENCES memories(memory_id) ON DELETE CASCADE,"
        "position INTEGER NOT NULL,"
        "tag TEXT NOT NULL,"
        "PRIMARY KEY(memory_id, position)"
        ")",
        "Unable to initialize memory tags table"
    );
}

SQLiteMemoryStore::~SQLiteMemoryStore() = default;

MemoryRecord SQLiteMemoryStore::save(
    std::string_view content,
    const std::vector<std::string>& tags
) {
    sqlite3* database = impl_->database.get();
    Transaction transaction(database);
    Statement insert_memory(
        database,
        "INSERT INTO memories(content, created) VALUES(?1, ?2)",
        "Unable to prepare memory insert"
    );
    bind_text(
        database,
        insert_memory.get(),
        1,
        content,
        "Unable to bind memory content"
    );

    const auto created = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()
    ).count();
    check_sqlite(
        database,
        sqlite3_bind_int64(insert_memory.get(), 2, created),
        "Unable to bind memory timestamp"
    );
    int result = sqlite3_step(insert_memory.get());
    if (result != SQLITE_DONE) {
        throw_sqlite_error(database, result, "Unable to insert memory");
    }
    const std::int64_t memory_id = sqlite3_last_insert_rowid(database);

    if (!tags.empty()) {
        Statement insert_tag(
            database,
            "INSERT INTO memory_tags(memory_id, position, tag) "
            "VALUES(?1, ?2, ?3)",
            "Unable to prepare memory tag insert"
        );
        for (std::size_t position = 0; position < tags.size(); ++position) {
            if (
                position >
                static_cast<std::size_t>(
                    std::numeric_limits<sqlite3_int64>::max()
                )
            ) {
                throw std::length_error("Too many tags in memory record");
            }
            check_sqlite(
                database,
                sqlite3_bind_int64(
                    insert_tag.get(),
                    1,
                    memory_id
                ),
                "Unable to bind memory tag identifier"
            );
            check_sqlite(
                database,
                sqlite3_bind_int64(
                    insert_tag.get(),
                    2,
                    static_cast<sqlite3_int64>(position)
                ),
                "Unable to bind memory tag position"
            );
            bind_text(
                database,
                insert_tag.get(),
                3,
                tags[position],
                "Unable to bind memory tag"
            );
            result = sqlite3_step(insert_tag.get());
            if (result != SQLITE_DONE) {
                throw_sqlite_error(database, result, "Unable to insert memory tag");
            }
            insert_tag.reset("Unable to reset memory tag insert");
        }
    }

    MemoryRecord record{
        memory_id,
        std::string(content),
        tags,
        created
    };
    transaction.commit();
    return record;
}

std::vector<MemoryRecord> SQLiteMemoryStore::search(
    std::string_view query,
    std::size_t limit
) {
    if (
        limit >
        static_cast<std::size_t>(
            std::numeric_limits<sqlite3_int64>::max()
        )
    ) {
        throw std::invalid_argument("Memory search limit is too large");
    }
    if (limit == 0) {
        return {};
    }

    sqlite3* database = impl_->database.get();
    Statement search_memories(
        database,
        "SELECT memory_id, content, created "
        "FROM memories "
        "WHERE content LIKE ?1 ESCAPE '!' "
        "ORDER BY created DESC, memory_id DESC "
        "LIMIT ?2",
        "Unable to prepare memory search"
    );
    const std::string pattern = make_like_pattern(query);
    bind_text(
        database,
        search_memories.get(),
        1,
        pattern,
        "Unable to bind memory search query"
    );
    check_sqlite(
        database,
        sqlite3_bind_int64(
            search_memories.get(),
            2,
            static_cast<sqlite3_int64>(limit)
        ),
        "Unable to bind memory search limit"
    );

    Statement search_tags(
        database,
        "SELECT tag FROM memory_tags "
        "WHERE memory_id = ?1 "
        "ORDER BY position",
        "Unable to prepare memory tag search"
    );
    std::vector<MemoryRecord> records;
    int result = SQLITE_OK;
    while ((result = sqlite3_step(search_memories.get())) == SQLITE_ROW) {
        MemoryRecord record{
            sqlite3_column_int64(search_memories.get(), 0),
            column_text(search_memories.get(), 1, "memory content"),
            {},
            sqlite3_column_int64(search_memories.get(), 2)
        };
        check_sqlite(
            database,
            sqlite3_bind_int64(search_tags.get(), 1, record.memory_id),
            "Unable to bind memory tag search identifier"
        );
        int tag_result = SQLITE_OK;
        while ((tag_result = sqlite3_step(search_tags.get())) == SQLITE_ROW) {
            record.tags.push_back(
                column_text(search_tags.get(), 0, "memory tag")
            );
        }
        if (tag_result != SQLITE_DONE) {
            throw_sqlite_error(database, tag_result, "Unable to read memory tags");
        }
        search_tags.reset("Unable to reset memory tag search");
        records.push_back(std::move(record));
    }
    if (result != SQLITE_DONE) {
        throw_sqlite_error(database, result, "Unable to search memories");
    }
    return records;
}

} // namespace ogk::infrastructure
