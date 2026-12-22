// The title of a group (docs/groups.md, "The title"). A group's keys come from its title, so two
// programs have to bring a title to exactly the same form.
#pragma once
#include <string>
#include <string_view>

namespace bmc::group {
constexpr int kMaxTitle = 64; // code points
enum class TitleFault { None, Empty, Long, Character };
// Character: one that no title may hold, or text that is no UTF-8. Looked for first, then Long.
TitleFault titleFault(std::string_view title);
// T of docs/groups.md. Throws Error(Argument) for a title with a fault.
std::string titleForm(std::string_view title);
} // namespace bmc::group
