#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace ogk::tools {

class ToolPolicy {
public:
    void set_allowlist(const std::vector<std::string>& names);
    void set_denylist(const std::vector<std::string>& names);

    bool is_allowed(std::string_view tool_name) const;

private:
    std::vector<std::string> allowlist_;
    std::vector<std::string> denylist_;
};

} // namespace ogk::tools
