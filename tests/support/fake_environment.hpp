#pragma once

#include <ogk/env/environment.hpp>

#include <cstddef>
#include <deque>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace ogk::env::testing {

class FakeEnvironment final : public Environment {
public:
    struct CallCounters {
        std::size_t read_text = 0;
        std::size_t write_text = 0;
        std::size_t read_binary = 0;
        std::size_t run_process = 0;
    };

    [[nodiscard]] std::string read_text(std::string_view path) override {
        ++call_counters_.read_text;
        if (read_text_error_.has_value()) {
            throw *read_text_error_;
        }

        const auto file = text_files_.find(std::string(path));
        if (file == text_files_.end()) {
            throw EnvironmentError(
                EnvironmentErrorKind::NotFound,
                "Text file not found"
            );
        }

        return file->second;
    }

    void write_text(
        std::string_view path,
        std::string_view content,
        bool overwrite
    ) override {
        ++call_counters_.write_text;
        if (write_text_error_.has_value()) {
            throw *write_text_error_;
        }

        const std::string key(path);
        const auto file = text_files_.find(key);
        const auto binary_file = binary_files_.find(key);
        if (
            !overwrite &&
            (file != text_files_.end() || binary_file != binary_files_.end())
        ) {
            throw EnvironmentError(
                EnvironmentErrorKind::ExecutionFailed,
                "Text file already exists"
            );
        }

        binary_files_.erase(key);
        text_files_.insert_or_assign(key, std::string(content));
    }

    [[nodiscard]] std::vector<std::byte> read_binary(
        std::string_view path
    ) override {
        ++call_counters_.read_binary;
        if (read_binary_error_.has_value()) {
            throw *read_binary_error_;
        }

        const auto file = binary_files_.find(std::string(path));
        if (file == binary_files_.end()) {
            throw EnvironmentError(
                EnvironmentErrorKind::NotFound,
                "Binary file not found"
            );
        }

        return file->second;
    }

    [[nodiscard]] ProcessResult run_process(
        const ProcessRequest& request
    ) override {
        ++call_counters_.run_process;
        process_request_history_.push_back(request);

        if (!process_outcomes_.empty()) {
            ProcessOutcome outcome = std::move(process_outcomes_.front());
            process_outcomes_.pop_front();
            if (const auto* error = std::get_if<EnvironmentError>(&outcome)) {
                throw *error;
            }
            return std::get<ProcessResult>(std::move(outcome));
        }

        if (process_error_.has_value()) {
            throw *process_error_;
        }

        if (process_result_.has_value()) {
            return *process_result_;
        }

        throw EnvironmentError(
            EnvironmentErrorKind::ExecutionFailed,
            "No process result was configured"
        );
    }

    void set_read_text_error(
        EnvironmentErrorKind kind,
        std::string message
    ) {
        read_text_error_.emplace(kind, std::move(message));
    }

    void clear_read_text_error() noexcept {
        read_text_error_.reset();
    }

    void set_write_text_error(
        EnvironmentErrorKind kind,
        std::string message
    ) {
        write_text_error_.emplace(kind, std::move(message));
    }

    void clear_write_text_error() noexcept {
        write_text_error_.reset();
    }

    void set_read_binary_error(
        EnvironmentErrorKind kind,
        std::string message
    ) {
        read_binary_error_.emplace(kind, std::move(message));
    }

    void clear_read_binary_error() noexcept {
        read_binary_error_.reset();
    }

    void enqueue_process_result(ProcessResult result) {
        process_outcomes_.emplace_back(std::move(result));
    }

    void enqueue_process_error(
        EnvironmentErrorKind kind,
        std::string message
    ) {
        process_outcomes_.emplace_back(
            std::in_place_type<EnvironmentError>,
            kind,
            std::move(message)
        );
    }

    void clear_process_outcomes() noexcept {
        process_outcomes_.clear();
    }

    [[nodiscard]] const CallCounters& call_counters() const noexcept {
        return call_counters_;
    }

    void reset_call_counters() noexcept {
        call_counters_ = {};
    }

    [[nodiscard]] const std::vector<ProcessRequest>&
    process_request_history() const noexcept {
        return process_request_history_;
    }

    void reset_call_history() noexcept {
        reset_call_counters();
        process_request_history_.clear();
    }

    void add_text_file(std::string path, std::string content) {
        binary_files_.erase(path);
        text_files_.insert_or_assign(
            std::move(path),
            std::move(content)
        );
    }

    void add_binary_file(
        std::string path,
        std::vector<std::byte> bytes
    ) {
        text_files_.erase(path);
        binary_files_.insert_or_assign(
            std::move(path),
            std::move(bytes)
        );
    }

    void set_process_result(ProcessResult result) {
        process_outcomes_.clear();
        process_error_.reset();
        process_result_.emplace(std::move(result));
    }

    void set_process_error(
        EnvironmentErrorKind kind,
        std::string message
    ) {
        process_outcomes_.clear();
        process_result_.reset();
        process_error_.emplace(kind, std::move(message));
    }

    [[nodiscard]] const std::string& get_written_file(
        std::string_view path
    ) const {
        const auto file = text_files_.find(std::string(path));
        if (file == text_files_.end()) {
            throw EnvironmentError(
                EnvironmentErrorKind::NotFound,
                "Text file not found"
            );
        }

        return file->second;
    }

private:
    using ProcessOutcome = std::variant<ProcessResult, EnvironmentError>;

    std::unordered_map<std::string, std::string> text_files_;
    std::unordered_map<std::string, std::vector<std::byte>> binary_files_;
    std::optional<EnvironmentError> read_text_error_;
    std::optional<EnvironmentError> write_text_error_;
    std::optional<EnvironmentError> read_binary_error_;
    CallCounters call_counters_;
    std::vector<ProcessRequest> process_request_history_;
    std::deque<ProcessOutcome> process_outcomes_;
    std::optional<ProcessResult> process_result_;
    std::optional<EnvironmentError> process_error_;
};

} // namespace ogk::env::testing
