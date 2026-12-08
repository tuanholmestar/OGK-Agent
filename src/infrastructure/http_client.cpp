#include <ogk/infrastructure/http_client.hpp>

namespace ogk::infrastructure {

HttpClientError::HttpClientError(
    HttpErrorKind kind,
    const std::string& message
) : std::runtime_error(message),
    kind_(kind) {}

HttpErrorKind HttpClientError::kind() const noexcept {
    return kind_;
}

} // namespace ogk::infrastructure
