#include <ogk/tools/web_search_tool.hpp>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace ogk::tools {
namespace {

constexpr std::chrono::milliseconds connect_timeout{2000};
constexpr std::chrono::milliseconds request_timeout{10000};
constexpr std::size_t response_limit_bytes = 1024 * 1024;
constexpr std::size_t snippet_limit_code_points = 4000;

ToolResult invalid_argument(std::string message, std::string field_path)
{
    return ToolResult::make_error(
        ErrorCode::InvalidArguments,
        std::move(message),
        std::move(field_path)
    );
}

bool is_valid_utf8(std::string_view text) noexcept
{
    std::size_t index = 0;
    while (index < text.size()) {
        const auto lead = static_cast<unsigned char>(text[index]);
        if (lead <= 0x7f) {
            ++index;
            continue;
        }

        std::size_t continuation_count = 0;
        unsigned char second_minimum = 0x80;
        unsigned char second_maximum = 0xbf;

        if (lead >= 0xc2 && lead <= 0xdf) {
            continuation_count = 1;
        }
        else if (lead == 0xe0) {
            continuation_count = 2;
            second_minimum = 0xa0;
        }
        else if (lead >= 0xe1 && lead <= 0xec) {
            continuation_count = 2;
        }
        else if (lead == 0xed) {
            continuation_count = 2;
            second_maximum = 0x9f;
        }
        else if (lead >= 0xee && lead <= 0xef) {
            continuation_count = 2;
        }
        else if (lead == 0xf0) {
            continuation_count = 3;
            second_minimum = 0x90;
        }
        else if (lead >= 0xf1 && lead <= 0xf3) {
            continuation_count = 3;
        }
        else if (lead == 0xf4) {
            continuation_count = 3;
            second_maximum = 0x8f;
        }
        else {
            return false;
        }

        if (continuation_count > text.size() - index - 1) {
            return false;
        }
        const auto second = static_cast<unsigned char>(text[index + 1]);
        if (second < second_minimum || second > second_maximum) {
            return false;
        }
        for (std::size_t offset = 2;
             offset <= continuation_count;
             ++offset) {
            const auto byte =
                static_cast<unsigned char>(text[index + offset]);
            if (byte < 0x80 || byte > 0xbf) {
                return false;
            }
        }
        index += continuation_count + 1;
    }
    return true;
}

std::string truncate_code_points(std::string_view text, std::size_t limit)
{
    std::size_t byte_count = 0;
    std::size_t code_point_count = 0;
    while (byte_count < text.size() && code_point_count < limit) {
        const auto lead = static_cast<unsigned char>(text[byte_count]);
        if (lead <= 0x7f) {
            ++byte_count;
        }
        else if (lead <= 0xdf) {
            byte_count += 2;
        }
        else if (lead <= 0xef) {
            byte_count += 3;
        }
        else {
            byte_count += 4;
        }
        ++code_point_count;
    }
    return std::string(text.substr(0, byte_count));
}

std::string encode_query_component(std::string_view value)
{
    constexpr char hex[] = "0123456789ABCDEF";
    std::string encoded;
    encoded.reserve(value.size());
    for (const char character : value) {
        const auto byte = static_cast<unsigned char>(character);
        const bool unreserved =
            (byte >= 'A' && byte <= 'Z') ||
            (byte >= 'a' && byte <= 'z') ||
            (byte >= '0' && byte <= '9') ||
            byte == '-' || byte == '.' || byte == '_' || byte == '~';
        if (unreserved) {
            encoded.push_back(character);
        }
        else {
            encoded.push_back('%');
            encoded.push_back(hex[byte >> 4]);
            encoded.push_back(hex[byte & 0x0f]);
        }
    }
    return encoded;
}

std::string make_request_url(
    std::string_view endpoint,
    std::string_view query
)
{
    const std::size_t fragment_position = endpoint.find('#');
    const std::string_view endpoint_without_fragment =
        endpoint.substr(0, fragment_position);
    const std::string_view fragment =
        fragment_position == std::string_view::npos
            ? std::string_view{}
            : endpoint.substr(fragment_position);

    std::string url(endpoint_without_fragment);
    if (url.find('?') == std::string::npos) {
        url.push_back('?');
    }
    else if (!url.empty() && url.back() != '?' && url.back() != '&') {
        url.push_back('&');
    }
    url += "q=";
    url += encode_query_component(query);
    url += "&format=json";
    url += fragment;
    return url;
}

ToolResult http_error_result(const infrastructure::HttpClientError& error)
{
    using infrastructure::HttpErrorKind;
    switch (error.kind()) {
    case HttpErrorKind::ConnectTimeout:
    case HttpErrorKind::RequestTimeout:
        return ToolResult::make_error(
            ErrorCode::Timeout,
            "Search request timed out"
        );
    case HttpErrorKind::Connection:
    case HttpErrorKind::Initialization:
    case HttpErrorKind::Transport:
        return ToolResult::make_error(
            ErrorCode::ResourceUnavailable,
            "Search backend is unavailable"
        );
    case HttpErrorKind::InvalidRequest:
    case HttpErrorKind::ResponseTooLarge:
        return ToolResult::make_error(
            ErrorCode::ExecutionFailed,
            "Search request or response could not be processed"
        );
    }
    return ToolResult::make_error(
        ErrorCode::ExecutionFailed,
        "Search request failed"
    );
}

ToolResult status_error_result(long status_code)
{
    if (status_code == 408 || status_code == 504) {
        return ToolResult::make_error(
            ErrorCode::Timeout,
            "Search backend request timed out"
        );
    }
    if (status_code == 429 ||
        (status_code >= 500 && status_code < 600)) {
        return ToolResult::make_error(
            ErrorCode::ResourceUnavailable,
            "Search backend is unavailable"
        );
    }
    return ToolResult::make_error(
        ErrorCode::ExecutionFailed,
        "Search backend returned an unsuccessful status"
    );
}

ToolResult malformed_response()
{
    return ToolResult::make_error(
        ErrorCode::ExecutionFailed,
        "Search backend returned an unusable response"
    );
}

} // namespace

WebSearchTool::WebSearchTool(
    std::string search_endpoint,
    std::unique_ptr<infrastructure::HttpClient> http_client
) : search_endpoint_(std::move(search_endpoint)),
    http_client_(std::move(http_client))
{
    if (search_endpoint_.empty()) {
        throw std::invalid_argument(
            "WebSearchTool search endpoint must not be empty"
        );
    }
    if (!http_client_) {
        throw std::invalid_argument(
            "WebSearchTool HttpClient dependency must not be null"
        );
    }
}

std::string_view WebSearchTool::name() const noexcept
{
    return "web_search";
}

std::string WebSearchTool::description() const
{
    return "Searches the configured SearXNG backend.";
}

nlohmann::json WebSearchTool::parameters() const
{
    return {
        {"type", "object"},
        {"properties", {
            {"query", {
                {"type", "string"},
                {"minLength", 1}
            }},
            {"max_results", {
                {"type", "integer"},
                {"minimum", 1},
                {"maximum", 10}
            }}
        }},
        {"required", nlohmann::json::array({"query"})},
        {"additionalProperties", false}
    };
}

ToolResult WebSearchTool::execute(const nlohmann::json& arguments)
{
    if (!arguments.is_object()) {
        return invalid_argument("Arguments must be an object", "/");
    }
    const auto query_iterator = arguments.find("query");
    if (query_iterator == arguments.end() ||
        !query_iterator->is_string()) {
        return invalid_argument(
            "Query is required and must be a string",
            "/query"
        );
    }
    const std::string& query =
        query_iterator->get_ref<const std::string&>();
    if (query.empty() || !is_valid_utf8(query)) {
        return invalid_argument(
            "Query must be non-empty valid UTF-8",
            "/query"
        );
    }

    std::size_t max_results = 5;
    const auto max_results_iterator = arguments.find("max_results");
    if (max_results_iterator != arguments.end()) {
        std::uint64_t requested_results = 0;
        if (max_results_iterator->type() ==
            nlohmann::json::value_t::number_integer) {
            const std::int64_t signed_value =
                max_results_iterator->get<std::int64_t>();
            if (signed_value < 1 || signed_value > 10) {
                return invalid_argument(
                    "max_results must be between 1 and 10",
                    "/max_results"
                );
            }
            requested_results = static_cast<std::uint64_t>(signed_value);
        }
        else if (max_results_iterator->type() ==
                 nlohmann::json::value_t::number_unsigned) {
            requested_results =
                max_results_iterator->get<std::uint64_t>();
            if (requested_results < 1 || requested_results > 10) {
                return invalid_argument(
                    "max_results must be between 1 and 10",
                    "/max_results"
                );
            }
        }
        else {
            return invalid_argument(
                "max_results must be an integer between 1 and 10",
                "/max_results"
            );
        }
        max_results = static_cast<std::size_t>(requested_results);
    }
    for (auto iterator = arguments.begin(); iterator != arguments.end(); ++iterator) {
        if (iterator.key() != "query" &&
            iterator.key() != "max_results") {
            return invalid_argument(
                "Unexpected argument",
                "/" + iterator.key()
            );
        }
    }

    infrastructure::HttpRequest request{
        "GET",
        make_request_url(search_endpoint_, query),
        {{"Accept", "application/json"}},
        "",
        connect_timeout,
        request_timeout,
        response_limit_bytes
    };

    infrastructure::HttpResponse response;
    try {
        response = http_client_->send(request);
    }
    catch (const infrastructure::HttpClientError& error) {
        return http_error_result(error);
    }

    if (response.status_code < 200 || response.status_code >= 300) {
        return status_error_result(response.status_code);
    }

    nlohmann::json payload;
    try {
        payload = nlohmann::json::parse(response.body);
    }
    catch (const nlohmann::json::exception&) {
        return malformed_response();
    }
    if (!payload.is_object()) {
        return malformed_response();
    }
    const auto results_iterator = payload.find("results");
    if (results_iterator == payload.end() || !results_iterator->is_array()) {
        return malformed_response();
    }

    nlohmann::json results = nlohmann::json::array();
    for (const nlohmann::json& result : *results_iterator) {
        if (results.size() >= max_results) {
            break;
        }
        if (!result.is_object()) {
            return malformed_response();
        }
        const auto title_iterator = result.find("title");
        const auto url_iterator = result.find("url");
        // SearXNG names the excerpt field "content".
        auto snippet_iterator = result.find("content");
        if (snippet_iterator == result.end()) {
            snippet_iterator = result.find("snippet");
        }
        if (title_iterator == result.end() ||
            !title_iterator->is_string() ||
            url_iterator == result.end() ||
            !url_iterator->is_string() ||
            snippet_iterator == result.end() ||
            !snippet_iterator->is_string()) {
            return malformed_response();
        }

        const std::string& title =
            title_iterator->get_ref<const std::string&>();
        const std::string& url =
            url_iterator->get_ref<const std::string&>();
        const std::string& snippet =
            snippet_iterator->get_ref<const std::string&>();
        if (!is_valid_utf8(title) ||
            !is_valid_utf8(url) ||
            !is_valid_utf8(snippet)) {
            return malformed_response();
        }
        results.push_back({
            {"title", title},
            {"url", url},
            {"snippet", truncate_code_points(
                snippet,
                snippet_limit_code_points
            )}
        });
    }

    return ToolResult::make_success({{"results", std::move(results)}});
}

} // namespace ogk::tools
