#pragma once

#include <ogk/infrastructure/http_client.hpp>

#include <deque>
#include <stdexcept>
#include <utility>
#include <variant>
#include <vector>

namespace ogk::infrastructure::testing {

class MockHttpClient final : public HttpClient {
public:
    void enqueue_response(HttpResponse response)
    {
        outcomes_.emplace_back(std::move(response));
    }

    void enqueue_error(HttpClientError error)
    {
        outcomes_.emplace_back(std::move(error));
    }

    const std::vector<HttpRequest>& request_history() const noexcept
    {
        return request_history_;
    }

    HttpResponse send(const HttpRequest& request) override
    {
        request_history_.push_back(request);

        if (outcomes_.empty()) {
            throw std::runtime_error(
                "MockHttpClient outcome queue is empty"
            );
        }

        Outcome outcome = std::move(outcomes_.front());
        outcomes_.pop_front();

        if (auto* response = std::get_if<HttpResponse>(&outcome)) {
            return std::move(*response);
        }

        throw std::get<HttpClientError>(std::move(outcome));
    }

private:
    using Outcome = std::variant<HttpResponse, HttpClientError>;

    std::deque<Outcome> outcomes_;
    std::vector<HttpRequest> request_history_;
};

} // namespace ogk::infrastructure::testing
