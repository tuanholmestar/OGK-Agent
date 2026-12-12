#include <ogk/harness/batch_runner.hpp>
#include <ogk/llm/ollama_client.hpp>

#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

std::string env_or(const char* name, const std::string& fallback) {
    const char* value = std::getenv(name);
    return (value != nullptr && value[0] != '\0') ? std::string(value) : fallback;
}

std::vector<ogk::harness::TaskDefinition> sample_tasks() {
    return {
        ogk::harness::TaskDefinition{
            "keyword-greeting",
            "Keyword evaluation sample",
            "Reply with exactly the word: done",
            ogk::harness::EvalType::Keyword,
            "done",
            3},
        ogk::harness::TaskDefinition{
            "write-hello-file",
            "Functional evaluation sample",
            "Create a file named hello.txt containing exactly: hello",
            ogk::harness::EvalType::Functional,
            "file_equals(\"hello.txt\", \"hello\")",
            5},
    };
}

} // namespace

int main(int argc, char* argv[]) {
    const std::string tasks_path = argc > 1 ? argv[1] : "";
    const std::filesystem::path output_directory =
        argc > 2 ? std::filesystem::path(argv[2]) : std::filesystem::path("phase5_results");
    const std::string model = argc > 3 ? argv[3] : env_or("OGK_MODEL", "llama3.1");

    std::vector<ogk::harness::TaskDefinition> tasks;
    try {
        tasks = tasks_path.empty()
            ? sample_tasks()
            : ogk::harness::TaskLoader::load_from_file(tasks_path);
    } catch (const ogk::harness::TaskLoadError& error) {
        std::cerr << "Failed to load tasks: " << error.what() << '\n';
        return 2;
    }

    ogk::llm::OllamaClientConfig client_config;
    client_config.base_url = env_or("OGK_OLLAMA_BASE_URL", "http://localhost:11434");
    client_config.model = model;
    ogk::llm::OllamaClient client(client_config);

    ogk::harness::HarnessConfig harness_config;
    harness_config.model = model;
    harness_config.workspace_root = output_directory / "workspaces";
    harness_config.skills_directory = "skills";

    ogk::harness::HarnessRunner runner(client, harness_config);
    ogk::harness::BatchRunner batch_runner(runner);
    const ogk::harness::BatchResult result = batch_runner.run(tasks, output_directory);

    std::cout << ogk::harness::batch_summary_to_json(result.summary).dump(2) << '\n';
    std::cout << "Trajectories and batch_summary.json written to "
              << output_directory.string() << '\n';
    return result.summary.passed == result.summary.total_tasks ? 0 : 1;
}
