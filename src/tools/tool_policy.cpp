#include <ogk/tools/tool_policy.hpp>

#include <algorithm>
#include <string>

namespace ogk::tools {

void ToolPolicy::set_allowlist(const std::vector<std::string>& names)
{
    allowlist_ = names;
}

void ToolPolicy::set_denylist(const std::vector<std::string>& names)
{
    denylist_ = names;
}

bool ToolPolicy::is_allowed(std::string_view tool_name) const
{
    const std::string name(tool_name);

    const bool is_in_allowlist =
        std::find(allowlist_.begin(), allowlist_.end(), name) !=
        allowlist_.end();
    const bool is_in_denylist =
        std::find(denylist_.begin(), denylist_.end(), name) !=
        denylist_.end();

    return is_in_allowlist && !is_in_denylist;
}

} // namespace ogk::tools
