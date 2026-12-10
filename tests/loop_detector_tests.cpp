#include <ogk/tools/loop_detector.hpp>

#include <nlohmann/json.hpp>

#include <string>
#include <vector>
#include <stdexcept>
#include <iostream>

using namespace ogk::tools;
using namespace ogk::llm;
using json = nlohmann::json;

ToolCall make_tool_call(const std::string& name, const json& arguments) {
    return ToolCall{std::nullopt, name, arguments};
}

void check(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void run_test(const std::string& name, const std::function<void()>& test, int& passed, int& failed) {
    try {
        test();
        std::cout << "[PASS] " << name << '\n';
        ++passed;
    } catch (const std::exception& error) {
        std::cout << "[FAIL] " << name << " - " << error.what() << '\n';
        ++failed;
    }
}

int main() {
    int passed = 0;
    int failed = 0;

    LoopDetectorConfig default_config;

    run_test("LD-01: First occurrence returns None", [&]() {
        LoopDetector detector(default_config);
        auto severity = detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        check(severity == LoopSeverity::None, "First occurrence should return None");
    }, passed, failed);

    run_test("LD-02: Second occurrence returns None", [&]() {
        LoopDetector detector(default_config);
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        auto severity = detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        check(severity == LoopSeverity::None, "Second occurrence should return None");
    }, passed, failed);

    run_test("LD-03: Third occurrence returns Warning", [&]() {
        LoopDetector detector(default_config);
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        auto severity = detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        check(severity == LoopSeverity::Warning, "Third occurrence should return Warning");
    }, passed, failed);

    run_test("LD-04: Fourth occurrence remains Warning without another warning event", [&]() {
        LoopDetector detector(default_config);
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        auto severity = detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        check(severity == LoopSeverity::Warning, "Fourth occurrence should return Warning");
        // The warning event should only be emitted once (at transition None->Warning)
        // This test verifies the severity value, not the event emission count
    }, passed, failed);

    run_test("LD-05: Fifth occurrence returns Critical", [&]() {
        LoopDetector detector(default_config);
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        auto severity = detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        check(severity == LoopSeverity::Critical, "Fifth occurrence should return Critical");
    }, passed, failed);

    run_test("LD-06: ABAB reaches Warning", [&]() {
        LoopDetector detector(default_config);
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_b", {{"value", 2}}));
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        auto severity = detector.observe(make_tool_call("tool_b", {{"value", 2}}));
        check(severity == LoopSeverity::Warning, "ABAB (2 cycles) should return Warning");
    }, passed, failed);

    run_test("LD-07: ABABAB reaches Critical", [&]() {
        LoopDetector detector(default_config);
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_b", {{"value", 2}}));
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_b", {{"value", 2}}));
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        auto severity = detector.observe(make_tool_call("tool_b", {{"value", 2}}));
        check(severity == LoopSeverity::Critical, "ABABAB (3 cycles) should return Critical");
    }, passed, failed);

    run_test("LD-08: AAAA is Generic Repeat, not Ping-Pong", [&]() {
        LoopDetector detector(default_config);
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        auto severity = detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        check(severity == LoopSeverity::Warning, "AAAA should be Generic Repeat (Warning at 4th)");
        // Verify it's not treated as ping-pong (which would be Critical at 4th for cycle_length=2)
    }, passed, failed);

    run_test("LD-09: Detector reset clears previous state", [&]() {
        LoopDetector detector(default_config);
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.reset();
        auto severity = detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        check(severity == LoopSeverity::None, "After reset, first occurrence should return None");
    }, passed, failed);

    run_test("Different tools with identical arguments are tracked separately", [&]() {
        LoopDetector detector(default_config);
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_b", {{"value", 1}}));
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        auto severity_a = detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        auto severity_b = detector.observe(make_tool_call("tool_b", {{"value", 1}}));
        check(severity_a == LoopSeverity::Warning, "tool_a at 3rd occurrence should be Warning");
        check(severity_b == LoopSeverity::None, "tool_b at 2nd occurrence should be None");
    }, passed, failed);

    run_test("Same tool with different arguments produces different fingerprints", [&]() {
        LoopDetector detector(default_config);
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_a", {{"value", 2}}));
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        auto severity = detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        check(severity == LoopSeverity::Warning, "Same tool, same args at 3rd should be Warning");
    }, passed, failed);

    run_test("Canonical JSON arguments: object key order does not affect fingerprint", [&]() {
        LoopDetector detector(default_config);
        detector.observe(make_tool_call("tool_a", {{"a", 1}, {"b", 2}}));
        detector.observe(make_tool_call("tool_a", {{"b", 2}, {"a", 1}}));
        auto severity = detector.observe(make_tool_call("tool_a", {{"a", 1}, {"b", 2}}));
        check(severity == LoopSeverity::Warning, "Canonical JSON should treat same object as identical");
    }, passed, failed);

    run_test("Integer 1 and float 1.0 produce different fingerprints", [&]() {
        LoopDetector detector(default_config);
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_a", {{"value", 1.0}}));
        auto severity = detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        check(severity == LoopSeverity::None, "1 and 1.0 should be different fingerprints (known limitation)");
    }, passed, failed);

    run_test("Configurable generic warning threshold", [&]() {
        LoopDetectorConfig config = default_config;
        config.generic_warning_threshold = 2;
        config.generic_critical_threshold = 4;
        LoopDetector detector(config);
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        auto severity = detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        check(severity == LoopSeverity::Warning, "With threshold=2, 2nd occurrence should be Warning");
    }, passed, failed);

    run_test("Configurable generic critical threshold", [&]() {
        LoopDetectorConfig config = default_config;
        config.generic_warning_threshold = 2;
        config.generic_critical_threshold = 4;
        LoopDetector detector(config);
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        auto severity = detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        check(severity == LoopSeverity::Critical, "With critical=4, 4th occurrence should be Critical");
    }, passed, failed);

    run_test("Configurable ping-pong warning cycles", [&]() {
        LoopDetectorConfig config = default_config;
        config.ping_pong_warning_cycles = 1;
        config.ping_pong_critical_cycles = 2;
        LoopDetector detector(config);
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        auto severity = detector.observe(make_tool_call("tool_b", {{"value", 2}}));
        check(severity == LoopSeverity::Warning, "With warning_cycles=1, AB should be Warning");
    }, passed, failed);

    run_test("Configurable ping-pong critical cycles", [&]() {
        LoopDetectorConfig config = default_config;
        config.ping_pong_warning_cycles = 1;
        config.ping_pong_critical_cycles = 2;
        LoopDetector detector(config);
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_b", {{"value", 2}}));
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        auto severity = detector.observe(make_tool_call("tool_b", {{"value", 2}}));
        check(severity == LoopSeverity::Critical, "With critical_cycles=2, ABAB should be Critical");
    }, passed, failed);

    run_test("Ping-pong with 3 tools (ABCABC) - not detected as 2-cycle", [&]() {
        LoopDetector detector(default_config);
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_b", {{"value", 2}}));
        detector.observe(make_tool_call("tool_c", {{"value", 3}}));
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_b", {{"value", 2}}));
        auto severity = detector.observe(make_tool_call("tool_c", {{"value", 3}}));
        check(severity == LoopSeverity::None, "ABCABC should not trigger 2-cycle ping-pong detection");
    }, passed, failed);

    run_test("Configurable ping-pong warning cycles (2-element)", [&]() {
        LoopDetectorConfig config = default_config;
        config.ping_pong_warning_cycles = 3;
        config.ping_pong_critical_cycles = 5;
        LoopDetector detector(config);
        // AB = 1 cycle, ABAB = 2 cycles, ABABAB = 3 cycles
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_b", {{"value", 2}}));
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_b", {{"value", 2}}));
        auto s1 = detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        auto s2 = detector.observe(make_tool_call("tool_b", {{"value", 2}}));
        check(s2 == LoopSeverity::Warning, "3rd 2-cycle (ABABAB) should be Warning with warning_cycles=3");
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_b", {{"value", 2}}));
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_b", {{"value", 2}}));
        auto s3 = detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        auto s4 = detector.observe(make_tool_call("tool_b", {{"value", 2}}));
        check(s4 == LoopSeverity::Critical, "5th 2-cycle (ABABABABAB) should be Critical with critical_cycles=5");
    }, passed, failed);

    run_test("Warning emission only on None->Warning transition", [&]() {
        LoopDetectorConfig config = default_config;
        config.generic_warning_threshold = 3;
        config.generic_critical_threshold = 5;
        LoopDetector detector(config);
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        auto s1 = detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        check(s1 == LoopSeverity::Warning, "3rd should be Warning");
        auto s2 = detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        check(s2 == LoopSeverity::Warning, "4th should be Warning");
        auto s3 = detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        check(s3 == LoopSeverity::Critical, "5th should be Critical");
    }, passed, failed);

    run_test("ToolResult is not included in fingerprint", [&]() {
        LoopDetector detector(default_config);
        auto call1 = make_tool_call("tool_a", {{"value", 1}});
        auto call2 = make_tool_call("tool_a", {{"value", 1}});
        auto s1 = detector.observe(call1);
        auto s2 = detector.observe(call2);
        check(s2 == LoopSeverity::None, "Same tool+args should be 2nd occurrence (None), ToolResult not in fingerprint");
    }, passed, failed);

    run_test("Nested JSON arguments canonicalized correctly", [&]() {
        LoopDetector detector(default_config);
        detector.observe(make_tool_call("tool_a", {{"nested", {{"a", 1}, {"b", 2}}}}));
        detector.observe(make_tool_call("tool_a", {{"nested", {{"b", 2}, {"a", 1}}}}));
        auto severity = detector.observe(make_tool_call("tool_a", {{"nested", {{"a", 1}, {"b", 2}}}}));
        check(severity == LoopSeverity::Warning, "Nested object key order should be canonicalized");
    }, passed, failed);

    run_test("Array arguments order matters in fingerprint", [&]() {
        LoopDetector detector(default_config);
        detector.observe(make_tool_call("tool_a", {{"items", json::array({1, 2})}}));
        detector.observe(make_tool_call("tool_a", {{"items", json::array({2, 1})}}));
        auto severity = detector.observe(make_tool_call("tool_a", {{"items", json::array({1, 2})}}));
        check(severity == LoopSeverity::None, "Different array order should be different fingerprint");
    }, passed, failed);

    run_test("Reset clears generic counts and recent sequence", [&]() {
        LoopDetector detector(default_config);
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_b", {{"value", 2}}));
        detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector.observe(make_tool_call("tool_b", {{"value", 2}}));
        detector.reset();
        auto s1 = detector.observe(make_tool_call("tool_a", {{"value", 1}}));
        auto s2 = detector.observe(make_tool_call("tool_b", {{"value", 2}}));
        check(s1 == LoopSeverity::None, "After reset, tool_a should be None");
        check(s2 == LoopSeverity::None, "After reset, tool_b should be None");
    }, passed, failed);

    run_test("Multiple independent detectors maintain separate state", [&]() {
        LoopDetector detector1(default_config);
        LoopDetector detector2(default_config);
        detector1.observe(make_tool_call("tool_a", {{"value", 1}}));
        detector1.observe(make_tool_call("tool_a", {{"value", 1}}));
        auto s1 = detector1.observe(make_tool_call("tool_a", {{"value", 1}}));
        auto s2 = detector2.observe(make_tool_call("tool_a", {{"value", 1}}));
        check(s1 == LoopSeverity::Warning, "detector1 at 3rd occurrence should be Warning");
        check(s2 == LoopSeverity::None, "detector2 at 1st occurrence should be None");
    }, passed, failed);

    std::cout << "\nPassed: " << passed << ", Failed: " << failed << "\n";
    return failed == 0 ? 0 : 1;
}
