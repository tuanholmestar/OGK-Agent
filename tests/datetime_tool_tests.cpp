#include <ogk/tools/datetime_tool.hpp>
#include <ogk/tools/tool_registry.hpp>
#include <ogk/tools/tool_policy.hpp>

#include <chrono>
#include <cmath>
#include <functional>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>

#include <nlohmann/json.hpp>

using namespace ogk::tools;
using json = nlohmann::json;

namespace {

void check(bool condition, const std::string& message)
{
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void run_test(const std::string& name, const std::function<void()>& test,
              int& passed, int& failed)
{
    try {
        test();
        std::cout << "[PASS] " << name << '\n';
        ++passed;
    }
    catch (const std::exception& error) {
        std::cout << "[FAIL] " << name << " - " << error.what() << '\n';
        ++failed;
    }
}

} // namespace

int main()
{
    int passed = 0;
    int failed = 0;

    run_test("DateTimeTool exposes a strict no-argument schema", [&]() {
        DateTimeTool tool;
        check(tool.name() == "get_time", "tool name should be get_time");
        check(!tool.description().empty(), "description should not be empty");
        const json schema = tool.parameters();
        check(schema["type"] == "object", "schema type should be object");
        check(schema["properties"].is_object(), "properties should be an object");
        check(schema["required"].empty(), "no arguments should be required");
        check(schema["additionalProperties"] == false,
              "unexpected arguments should be rejected");
    }, passed, failed);

    run_test("DateTimeTool returns a valid current UTC timestamp", [&]() {
        DateTimeTool tool;
        const ToolResult result = tool.execute(json::object());
        check(result.success(), "get_time should succeed");
        check(result.data().contains("utc"), "result should contain utc");
        check(result.data().contains("unix_seconds"),
              "result should contain unix_seconds");

        const std::string utc = result.data().at("utc").get<std::string>();
        check(utc.size() == 20 && utc[10] == 'T' && utc[19] == 'Z',
              "utc should be ISO 8601 with a Z suffix");
        check(utc.find(':') != std::string::npos,
              "utc should contain a time component");

        const auto expected_seconds =
            std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()
            ).count();
        const auto reported_seconds =
            result.data().at("unix_seconds").get<long long>();
        check(std::abs(static_cast<double>(reported_seconds - expected_seconds)) <= 120,
              "reported unix time should be close to the current time");
    }, passed, failed);

    run_test("DateTimeTool rejects unexpected arguments", [&]() {
        DateTimeTool tool;
        const ToolResult result = tool.execute(json{{"unexpected", 1}});
        check(!result.success(), "unexpected arguments should fail");
        check(result.error().has_value(), "error should be present");
        check(result.error()->code == ErrorCode::InvalidArguments,
              "error code should be InvalidArguments");
        check(result.error()->field_path.has_value() &&
              *result.error()->field_path == "/unexpected",
              "field path should point to the unexpected argument");
    }, passed, failed);

    run_test("DateTimeTool rejects non-object arguments", [&]() {
        DateTimeTool tool;
        const ToolResult result = tool.execute(json::array({1, 2, 3}));
        check(!result.success(), "non-object arguments should fail");
        check(result.error().has_value() &&
              result.error()->code == ErrorCode::InvalidArguments,
              "error code should be InvalidArguments");
    }, passed, failed);

    run_test("DateTimeTool is available through the tool registry", [&]() {
        ToolPolicy policy;
        policy.set_allowlist({"get_time"});
        ToolRegistry registry(policy);
        registry.register_tool(std::make_unique<DateTimeTool>());

        const ToolResult result = registry.execute("get_time", json::object());
        check(result.success(), "registry should execute get_time");
        check(result.data().contains("utc"), "registry result should contain utc");
    }, passed, failed);

    std::cout << "\n" << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}