#include <ogk/llm/llm_probe.hpp>
#include <ogk/llm/runtime_config.hpp>

#include <cstdlib>
#include <exception>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>

namespace {

std::optional<std::string> argument_value(
    int argc,
    char* argv[],
    int& index,
    std::string_view name
) {
    const std::string current = argv[index];
    if (current == name) {
        if (index + 1 >= argc) {
            std::cerr << "Missing value for " << name << '\n';
            std::exit(2);
        }
        return argv[++index];
    }
    return std::nullopt;
}

std::optional<int> parse_timeout(std::string_view value) {
    if (value.empty()) {
        return std::nullopt;
    }
    const std::string owned(value);
    char* end = nullptr;
    const long parsed = std::strtol(owned.c_str(), &end, 10);
    if (end == owned.c_str() || *end != '\0' || parsed <= 0 ||
        parsed > 24 * 60 * 60) {
        return std::nullopt;
    }
    return static_cast<int>(parsed);
}

void print_usage() {
    std::cout
        << "Usage: ogk_llm_probe [options]\n"
        << "\n"
        << "Options:\n"
        << "  --provider <name>       ollama, openai, openai_compatible, strata, or cerebras\n"
        << "  --base-url <url>        OpenAI-compatible/Strata base URL or Ollama base URL\n"
        << "  --model <model>         model ID\n"
        << "  --timeout <seconds>     request timeout (also caps connect timeout)\n"
        << "  --config <path>         non-secret JSON config file (default: $OGK_LLM_CONFIG)\n"
        << "  --json                  emit a JSON result instead of text\n"
        << "  -h, --help              show this help\n"
        << "\n"
        << "The API key is read from OGK_LLM_API_KEY (or legacy provider variables).\n"
        << "It must not be passed on the command line.\n";
}

} // namespace

int main(int argc, char* argv[]) {
    std::string provider;
    std::string base_url;
    std::string model;
    std::string config_path;
    bool json_output = false;
    int timeout_seconds = 0;

    for (int index = 1; index < argc; ++index) {
        const std::string argument = argv[index];
        if (argument == "-h" || argument == "--help") {
            print_usage();
            return 0;
        }
        if (argument == "--json") {
            json_output = true;
            continue;
        }
        if (argument == "--provider") {
            const auto value = argument_value(argc, argv, index, "--provider");
            if (!value.has_value()) {
                return 2;
            }
            provider = *value;
            continue;
        }
        if (argument == "--base-url") {
            const auto value = argument_value(argc, argv, index, "--base-url");
            if (!value.has_value()) {
                return 2;
            }
            base_url = *value;
            continue;
        }
        if (argument == "--model") {
            const auto value = argument_value(argc, argv, index, "--model");
            if (!value.has_value()) {
                return 2;
            }
            model = *value;
            continue;
        }
        if (argument == "--timeout") {
            const auto value = argument_value(argc, argv, index, "--timeout");
            if (!value.has_value()) {
                return 2;
            }
            const auto parsed = parse_timeout(*value);
            if (!parsed.has_value()) {
                std::cerr << "Invalid --timeout value: " << *value << '\n';
                return 2;
            }
            timeout_seconds = *parsed;
            continue;
        }
        if (argument == "--config") {
            const auto value = argument_value(argc, argv, index, "--config");
            if (!value.has_value()) {
                return 2;
            }
            config_path = *value;
            continue;
        }

        std::cerr << "Unknown argument: " << argument << '\n';
        print_usage();
        return 2;
    }

    try {
        ogk::llm::RuntimeConfig config =
            ogk::llm::load_runtime_config(
                ogk::llm::process_environment(),
                config_path
            );

        if (!provider.empty()) {
            const auto parsed = ogk::llm::parse_provider(provider);
            if (!parsed.has_value()) {
                std::cerr << "Invalid provider: " << provider << '\n';
                return 2;
            }
            config.provider = *parsed;
        }
        if (!base_url.empty()) {
            config.base_url = base_url;
        }
        if (!model.empty()) {
            config.model = model;
        }
        if (timeout_seconds > 0) {
            config.request_timeout_seconds = timeout_seconds;
            if (config.connect_timeout_seconds > timeout_seconds) {
                config.connect_timeout_seconds = timeout_seconds;
            }
        }

        const ogk::llm::ProbeResult probe =
            ogk::llm::probe_llm(config);

        if (json_output) {
            std::cout << ogk::llm::to_probe_json(probe).dump(2) << '\n';
        }
        else {
            std::cout << ogk::llm::format_probe_text(probe);
        }
        return ogk::llm::probe_exit_code(probe.status);
    }
    catch (const std::exception& error) {
        std::cerr << "Configuration error: " << error.what() << '\n';
        return 2;
    }
    catch (...) {
        std::cerr << "Unknown configuration error\n";
        return 2;
    }
}