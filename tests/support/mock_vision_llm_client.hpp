#pragma once

#include <ogk/llm/llm_client.hpp>
#include <ogk/llm/llm_errors.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ogk::llm::testing {

class MockVisionLLMClient final : public LLMClient {
public:
    enum class Failure {
        None,
        UnsupportedVision,
        Connection,
        Timeout,
        InvalidResponse
    };

    ChatResponse chat(const ChatRequest& request) override
    {
        requests.push_back(request);

        switch (failure) {
        case Failure::None:
            return response;
        case Failure::UnsupportedVision:
            throw ApiError(400, "Model does not support images", "");
        case Failure::Connection:
            throw ConnectionError("Private transport details");
        case Failure::Timeout:
            throw TimeoutError(TimeoutKind::Request, "Private timeout details");
        case Failure::InvalidResponse:
            throw ResponseParseError("Private parse details");
        }

        throw LLMError("Unexpected mock failure");
    }

    std::vector<ChatRequest> requests;
    Failure failure = Failure::None;
    ChatResponse response{
        Message{
            MessageRole::Assistant,
            {TextContent{"Image analysis"}},
            {},
            std::nullopt,
            std::nullopt
        },
        std::nullopt,
        std::nullopt
    };
};

namespace test_support {

inline std::vector<std::byte> decode_base64(std::string_view encoded)
{
    constexpr std::string_view alphabet =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::vector<std::byte> decoded;
    std::uint32_t buffer = 0;
    unsigned int available_bits = 0;

    for (const char character : encoded) {
        if (character == '=') {
            break;
        }
        const std::size_t value = alphabet.find(character);
        if (value == std::string_view::npos) {
            return {};
        }
        buffer = (buffer << 6) | static_cast<std::uint32_t>(value);
        available_bits += 6;
        if (available_bits >= 8) {
            available_bits -= 8;
            decoded.push_back(static_cast<std::byte>(
                (buffer >> available_bits) & 0xff
            ));
        }
    }
    return decoded;
}

inline std::vector<std::byte> make_png_bytes()
{
    return decode_base64(
        "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8DwHwAFAAH/iZk9HQAAAABJRU5ErkJggg=="
    );
}

inline std::vector<std::byte> make_jpeg_bytes()
{
    return decode_base64(
        "/9j/4AAQSkZJRgABAQAAAQABAAD/2wBDAP//////////////////////////////////////////////////////////////////////////////////////2wBDAf//////////////////////////////////////////////////////////////////////////////////////wAARCAABAAEDASIAAhEBAxEB/8QAFQABAQAAAAAAAAAAAAAAAAAAAAX/xAAUEAEAAAAAAAAAAAAAAAAAAAAA/9oADAMBAAIQAxAAAAH/xAAUEAEAAAAAAAAAAAAAAAAAAAAA/9oACAEBAAE/AKf/xAAUEQEAAAAAAAAAAAAAAAAAAAAA/9oACAEDAQE/AKf/xAAUEQEAAAAAAAAAAAAAAAAAAAAA/9oACAECAQE/AKf/xAAUEAEAAAAAAAAAAAAAAAAAAAAA/9oACAEBAAY/Al//2Q=="
    );
}

} // namespace test_support
} // namespace ogk::llm::testing
