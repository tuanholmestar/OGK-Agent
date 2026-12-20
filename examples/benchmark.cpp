#include <ogk/harness/batch_runner.hpp>
#include <ogk/harness/task_definition.hpp>
#include <ogk/llm/runtime_config.hpp>

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

std::string env_or(const char* name, const std::string& fallback) {
    const char* value = std::getenv(name);
    return (value != nullptr && value[0] != '\0') ? std::string(value) : fallback;
}

} // namespace

int main(int argc, char* argv[]) {
    const std::string dataset_path = argc > 1 ? argv[1] :
        env_or("OGK_BENCHMARK_DATASET", "benchmarks/ogk-core/dataset.json");
    const std::filesystem::path output_root = argc > 2 ?
        std::filesystem::path(argv[2]) :
        std::filesystem::path("benchmark_results");

    ogk::llm::RuntimeConfig config;
    try {
        config = ogk::llm::load_runtime_config(
            ogk::llm::process_environment()
        );
    }
    catch (const std::exception& error) {
        std::cerr << "Failed to load LLM runtime configuration: " << error.what() << '\n';
        return 2;
    }

    if (argc > 3 && !std::string(argv[3]).empty()) {
        config.model = argv[3];
    }

    std::vector<ogk::harness::TaskDefinition> tasks;
    try {
        tasks = ogk::harness::TaskLoader::load_from_file(dataset_path);
        std::cout << "Loaded " << tasks.size() << " tasks from " << dataset_path << '\n';
        if (tasks.empty()) {
            std::cerr << "Dataset contains no tasks: " << dataset_path << '\n';
            return 2;
        }
    } catch (const ogk::harness::TaskLoadError& error) {
        std::cerr << "Failed to load tasks: " << error.what() << '\n';
        return 2;
    }

    std::unique_ptr<ogk::llm::LLMClient> client;
    try {
        client = ogk::llm::make_llm_client(config);
    }
    catch (const std::exception& error) {
        std::cerr << "Failed to construct LLM client: " << error.what() << '\n';
        return 2;
    }

    ogk::harness::HarnessConfig harness_config;
    harness_config.model = config.model;
    harness_config.workspace_root = output_root / "workspaces";
    harness_config.skills_directory = "skills";
    harness_config.agent_config.chat_options.temperature = 0.0;
    if (config.temperature.has_value()) {
        harness_config.agent_config.chat_options.temperature = *config.temperature;
    }
    harness_config.agent_config.chat_options.seed = 42;

    ogk::harness::HarnessRunner runner(*client, harness_config);
    ogk::harness::BatchRunner batch_runner(runner);

    std::ifstream dataset_file(dataset_path);
    if (!dataset_file) {
        std::cerr << "Failed to open dataset file: " << dataset_path << '\n';
        return 2;
    }
    nlohmann::json dataset_json;
    try {
        dataset_json = nlohmann::json::parse(dataset_file);
    } catch (const std::exception& error) {
        std::cerr << "Failed to parse dataset file '" << dataset_path << "': " << error.what() << '\n';
        return 2;
    }
    std::string dataset_id = "unknown";
    std::string dataset_version = "unknown";
    if (dataset_json.is_object() && dataset_json.contains("dataset") &&
        dataset_json["dataset"].is_object()) {
        dataset_id = dataset_json["dataset"].value("dataset_id", "unknown");
        dataset_version = dataset_json["dataset"].value("version", "unknown");
    }
    batch_runner.set_dataset_info({dataset_id, dataset_version});

    const std::filesystem::path output_directory = output_root /
        ("run-" + std::to_string(std::chrono::system_clock::now().time_since_epoch().count()));

    std::cout << "Running benchmark with model: " << config.model << '\n';
    std::cout << "Dataset: " << dataset_id << " v" << dataset_version << '\n';
    std::cout << "Output directory: " << output_directory.string() << '\n';
    std::cout << "Workspace root: " << harness_config.workspace_root.string() << '\n';
    std::cout << "Temperature: 0, Seed: 42 (note: does not guarantee deterministic output)\n\n";

    ogk::harness::BatchResult result;
    try {
        result = batch_runner.run(tasks, output_directory);
    } catch (const std::exception& error) {
        std::cerr << "Benchmark run failed: " << error.what() << '\n';
        return 1;
    }

    std::cout << "\n=== Benchmark Summary ===\n";
    std::cout << ogk::harness::batch_summary_to_json(result.summary).dump(2) << '\n';
    std::cout << "\nArtifacts written to:\n";
    std::cout << "  " << output_directory.string() << "/\n";
    std::cout << "    run_manifest.json\n";
    std::cout << "    batch_summary.json\n";
    for (const auto& traj : result.trajectories) {
        std::cout << "    trajectory_" << traj.task_id << ".json\n";
    }

    return result.summary.passed == result.summary.total_tasks ? 0 : 1;
}