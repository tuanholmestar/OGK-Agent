#pragma once

#include <ogk/infrastructure/http_client.hpp>

namespace ogk::infrastructure {

class CurlHttpClient final : public HttpClient {
public:
    HttpResponse send(
        const HttpRequest& request
    ) override;
};

} // namespace ogk::infrastructure
