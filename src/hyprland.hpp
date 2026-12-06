#pragma once

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

namespace capsule {

std::optional<double> hyprland_focused_monitor_scale();
bool hyprland_focus_window(std::optional<std::string_view> wm_class,
                           const std::vector<uint32_t>& pids);

} // namespace capsule
