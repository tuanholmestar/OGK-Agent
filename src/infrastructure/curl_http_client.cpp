#include <ogk/infrastructure/curl_http_client.hpp>

#include <curl/curl.h>

#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace ogk::infrastructure {
namespace {

void initialize_curl()
{
    static std::once_flag flag;
    static CURLcode result = CURLE_OK;

    try {
        std::call_once(flag, [] {
            result = curl_global_init(CURL_GLOBAL_DEFAULT);
        });
    }
    catch (const std::system_error& error) {
        throw HttpClientError(
            HttpErrorKind::Initialization,
            std::string("Failed to initialize libcurl: ") + error.what()
        );
    }

    if (result != CURLE_OK) {
        throw HttpClientError(
            HttpErrorKind::Initialization,
            std::string("Failed to initialize libcurl: ") +
                curl_easy_strerror(result)
        );
    }
}

struct CurlDeleter {
    void operator()(CURL* handle) const noexcept
    {
        if (handle) {
            curl_easy_cleanup(handle);
        }
    }
};

struct CurlListDeleter {
    void operator()(curl_slist* list) const noexcept
    {
        if (list) {
            curl_slist_free_all(list);
        }
    }
};

using CurlHandle = std::unique_ptr<CURL, CurlDeleter>;
using CurlList = std::unique_ptr<curl_slist, CurlListDeleter>;

struct ResponseData {
    std::string body;
    std::vector<std::pair<std::string, std::string>> headers;
    std::size_t response_limit_bytes;
    bool response_too_large = false;
    bool callback_failed = false;
};

bool contains_crlf_or_nul(std::string_view value) noexcept
{
    return value.find_first_of("\r\n\0", 0, 3) != std::string_view::npos;
}

bool has_scheme(std::string_view url, std::string_view scheme) noexcept
{
    if (url.size() < scheme.size()) {
        return false;
    }

    for (std::size_t i = 0; i < scheme.size(); ++i) {
        char character = url[i];

        if (character >= 'A' && character <= 'Z') {
            character = static_cast<char>(character - 'A' + 'a');
        }

        if (character != scheme[i]) {
            return false;
        }
    }

    return true;
}

void validate_timeout(
    std::chrono::milliseconds timeout,
    const char* name
)
{
    const auto count = timeout.count();

    if (count <= 0 ||
        static_cast<std::uintmax_t>(count) >
            static_cast<std::uintmax_t>(std::numeric_limits<long>::max())) {
        throw HttpClientError(
            HttpErrorKind::InvalidRequest,
            std::string(name) +
                " must be positive and fit in a long millisecond value"
        );
    }
}

void validate_request(const HttpRequest& request)
{
    if (request.method.empty() ||
        contains_crlf_or_nul(request.method)) {
        throw HttpClientError(
            HttpErrorKind::InvalidRequest,
            "HTTP method must be non-empty and must not contain CR, LF, or NUL"
        );
    }

    if (contains_crlf_or_nul(request.url) ||
        (!has_scheme(request.url, "http://") &&
         !has_scheme(request.url, "https://"))) {
        throw HttpClientError(
            HttpErrorKind::InvalidRequest,
            "HTTP URL must use the HTTP or HTTPS scheme"
        );
    }

    for (const auto& [name, value] : request.headers) {
        if (contains_crlf_or_nul(name) ||
            contains_crlf_or_nul(value)) {
            throw HttpClientError(
                HttpErrorKind::InvalidRequest,
                "HTTP headers must not contain CR, LF, or NUL"
            );
        }
    }

    validate_timeout(request.connect_timeout, "connect_timeout");
    validate_timeout(request.request_timeout, "request_timeout");

    if (static_cast<std::uintmax_t>(request.body.size()) >
        static_cast<std::uintmax_t>(
            std::numeric_limits<curl_off_t>::max()
        )) {
        throw HttpClientError(
            HttpErrorKind::InvalidRequest,
            "HTTP request body is too large for libcurl"
        );
    }
}

HttpErrorKind kind_for_curl_error(CURLcode code) noexcept
{
    switch (code) {
    case CURLE_FAILED_INIT:
        return HttpErrorKind::Initialization;

    case CURLE_URL_MALFORMAT:
    case CURLE_UNSUPPORTED_PROTOCOL:
    case CURLE_BAD_FUNCTION_ARGUMENT:
        return HttpErrorKind::InvalidRequest;

    case CURLE_COULDNT_RESOLVE_PROXY:
    case CURLE_COULDNT_RESOLVE_HOST:
    case CURLE_COULDNT_CONNECT:
        return HttpErrorKind::Connection;

    default:
        return HttpErrorKind::Transport;
    }
}

[[noreturn]] void throw_curl_error(
    CURLcode code,
    const char* error_buffer,
    const char* operation
)
{
    const char* detail =
        error_buffer && error_buffer[0] != '\0'
            ? error_buffer
            : curl_easy_strerror(code);

    throw HttpClientError(
        kind_for_curl_error(code),
        std::string(operation) + ": " + detail
    );
}

HttpErrorKind timeout_error_kind(CURL* curl, CURLcode& info_result)
{
#if LIBCURL_VERSION_NUM >= 0x073D00
    curl_off_t connect_time_microseconds = 0;
    info_result = curl_easy_getinfo(
        curl,
        CURLINFO_CONNECT_TIME_T,
        &connect_time_microseconds
    );

    return connect_time_microseconds <= 0
        ? HttpErrorKind::ConnectTimeout
        : HttpErrorKind::RequestTimeout;
#else
    double connect_time_seconds = 0.0;
    info_result = curl_easy_getinfo(
        curl,
        CURLINFO_CONNECT_TIME,
        &connect_time_seconds
    );

    return connect_time_seconds <= 0.0
        ? HttpErrorKind::ConnectTimeout
        : HttpErrorKind::RequestTimeout;
#endif
}

std::size_t write_body(
    char* data,
    std::size_t size,
    std::size_t count,
    void* user_data
) noexcept
{
    auto* response = static_cast<ResponseData*>(user_data);

    if (!response || (size != 0 &&
                      count > std::numeric_limits<std::size_t>::max() / size)) {
        if (response) {
            response->callback_failed = true;
        }
        return 0;
    }

    const std::size_t bytes = size * count;

    if (bytes == 0) {
        return 0;
    }

    if (bytes > response->response_limit_bytes - response->body.size()) {
        response->response_too_large = true;
        return 0;
    }

    try {
        response->body.append(data, bytes);
        return bytes;
    }
    catch (...) {
        response->callback_failed = true;
        return 0;
    }
}

std::size_t write_header(
    char* data,
    std::size_t size,
    std::size_t count,
    void* user_data
) noexcept
{
    auto* response = static_cast<ResponseData*>(user_data);

    if (!response || (size != 0 &&
                      count > std::numeric_limits<std::size_t>::max() / size)) {
        if (response) {
            response->callback_failed = true;
        }
        return 0;
    }

    const std::size_t bytes = size * count;

    if (bytes == 0) {
        return 0;
    }

    std::string_view line(data, bytes);

    while (!line.empty() &&
           (line.back() == '\r' || line.back() == '\n')) {
        line.remove_suffix(1);
    }

    if (line.empty()) {
        return bytes;
    }

    const std::size_t separator = line.find(':');

    if (separator == std::string_view::npos) {
        return bytes;
    }

    std::string_view value = line.substr(separator + 1);
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) {
        value.remove_prefix(1);
    }

    try {
        response->headers.emplace_back(
            line.substr(0, separator),
            value
        );
        return bytes;
    }
    catch (...) {
        response->callback_failed = true;
        return 0;
    }
}

} // namespace

HttpResponse CurlHttpClient::send(const HttpRequest& request)
{
    validate_request(request);
    initialize_curl();

    CurlHandle curl(curl_easy_init());

    if (!curl) {
        throw HttpClientError(
            HttpErrorKind::Initialization,
            "Failed to create CURL handle"
        );
    }

    CurlList headers;

    for (const auto& [name, value] : request.headers) {
        const std::string header = name + ": " + value;
        curl_slist* appended = curl_slist_append(headers.get(), header.c_str());

        if (!appended) {
            throw HttpClientError(
                HttpErrorKind::Initialization,
                "Failed to allocate HTTP header list"
            );
        }

        headers.release();
        headers.reset(appended);
    }

    ResponseData response{
        {},
        {},
        request.response_limit_bytes
    };
    char error_buffer[CURL_ERROR_SIZE] = {};

    auto set_option = [&](CURLoption option, auto value, const char* name) {
        const CURLcode code = curl_easy_setopt(
            curl.get(),
            option,
            value
        );

        if (code != CURLE_OK) {
            throw_curl_error(code, error_buffer, name);
        }
    };

    set_option(CURLOPT_ERRORBUFFER, error_buffer, "CURLOPT_ERRORBUFFER");
    set_option(CURLOPT_URL, request.url.c_str(), "CURLOPT_URL");
#if LIBCURL_VERSION_NUM >= 0x075500
    set_option(
        CURLOPT_PROTOCOLS_STR,
        "http,https",
        "CURLOPT_PROTOCOLS_STR"
    );
#else
    set_option(
        CURLOPT_PROTOCOLS,
        static_cast<long>(CURLPROTO_HTTP | CURLPROTO_HTTPS),
        "CURLOPT_PROTOCOLS"
    );
#endif
    set_option(
        CURLOPT_HTTPHEADER,
        headers.get(),
        "CURLOPT_HTTPHEADER"
    );
    set_option(
        CURLOPT_CONNECTTIMEOUT_MS,
        static_cast<long>(request.connect_timeout.count()),
        "CURLOPT_CONNECTTIMEOUT_MS"
    );
    set_option(
        CURLOPT_TIMEOUT_MS,
        static_cast<long>(request.request_timeout.count()),
        "CURLOPT_TIMEOUT_MS"
    );
    set_option(CURLOPT_NOSIGNAL, 1L, "CURLOPT_NOSIGNAL");
    set_option(CURLOPT_FOLLOWLOCATION, 0L, "CURLOPT_FOLLOWLOCATION");
    set_option(CURLOPT_SSL_VERIFYPEER, 1L, "CURLOPT_SSL_VERIFYPEER");
    set_option(CURLOPT_SSL_VERIFYHOST, 2L, "CURLOPT_SSL_VERIFYHOST");
    set_option(
        CURLOPT_WRITEFUNCTION,
        write_body,
        "CURLOPT_WRITEFUNCTION"
    );
    set_option(CURLOPT_WRITEDATA, &response, "CURLOPT_WRITEDATA");
    set_option(
        CURLOPT_HEADERFUNCTION,
        write_header,
        "CURLOPT_HEADERFUNCTION"
    );
    set_option(CURLOPT_HEADERDATA, &response, "CURLOPT_HEADERDATA");
    set_option(
        CURLOPT_CUSTOMREQUEST,
        request.method.c_str(),
        "CURLOPT_CUSTOMREQUEST"
    );

    if (request.method == "HEAD" && request.body.empty()) {
        set_option(CURLOPT_NOBODY, 1L, "CURLOPT_NOBODY");
    }
    else if (!request.body.empty()) {
        set_option(
            CURLOPT_POSTFIELDS,
            request.body.c_str(),
            "CURLOPT_POSTFIELDS"
        );
        set_option(
            CURLOPT_POSTFIELDSIZE_LARGE,
            static_cast<curl_off_t>(request.body.size()),
            "CURLOPT_POSTFIELDSIZE_LARGE"
        );
    }

    const CURLcode result = curl_easy_perform(curl.get());

    if (result != CURLE_OK) {
        if (response.response_too_large) {
            throw HttpClientError(
                HttpErrorKind::ResponseTooLarge,
                "HTTP response body exceeds response_limit_bytes"
            );
        }

        if (response.callback_failed) {
            throw HttpClientError(
                HttpErrorKind::Transport,
                "Failed to collect HTTP response"
            );
        }

        if (result == CURLE_OPERATION_TIMEDOUT) {
            CURLcode info_result = CURLE_OK;
            const HttpErrorKind kind =
                timeout_error_kind(curl.get(), info_result);

            if (info_result != CURLE_OK) {
                throw HttpClientError(
                    HttpErrorKind::Transport,
                    std::string("Failed to classify libcurl timeout: ") +
                        curl_easy_strerror(info_result)
                );
            }

            const char* detail =
                error_buffer[0] != '\0'
                    ? error_buffer
                    : curl_easy_strerror(result);

            throw HttpClientError(kind, detail);
        }

        throw_curl_error(result, error_buffer, "curl_easy_perform");
    }

    long status_code = 0;
    const CURLcode info_result = curl_easy_getinfo(
        curl.get(),
        CURLINFO_RESPONSE_CODE,
        &status_code
    );

    if (info_result != CURLE_OK) {
        throw_curl_error(
            info_result,
            error_buffer,
            "CURLINFO_RESPONSE_CODE"
        );
    }

    return {
        status_code,
        std::move(response.headers),
        std::move(response.body)
    };
}

} // namespace ogk::infrastructure
