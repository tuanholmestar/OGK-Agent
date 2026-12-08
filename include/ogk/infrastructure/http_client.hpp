#pragma once

#include <chrono>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace ogk::infrastructure {

struct HttpRequest {
    std::string method;
    std::string url;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
    std::chrono::milliseconds connect_timeout;
    std::chrono::milliseconds request_timeout;
    std::size_t response_limit_bytes;
};

struct HttpResponse {
    long status_code;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string body;
};

class HttpClient {
public:
    virtual ~HttpClient() = default;

    virtual HttpResponse send(
        const HttpRequest& request
    ) = 0;
};

enum class HttpErrorKind {
    InvalidRequest,
    Initialization,
    Connection,
    ConnectTimeout,
    RequestTimeout,
    ResponseTooLarge,
    Transport
};

class HttpClientError : public std::runtime_error {
public:
    HttpClientError(
        HttpErrorKind kind,
        const std::string& message
    );

    HttpErrorKind kind() const noexcept;

private:
    HttpErrorKind kind_;
};

} // namespace ogk::infrastructure
