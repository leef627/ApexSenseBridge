#pragma once

#include "core/DeviceInfo.h"
#include <algorithm>
#include <optional>
#include <string>
#include <vector>

namespace asb::cli {

inline bool canTakeOver(bool automatic, const std::string& preferred, const std::string& candidate) {
    return automatic || preferred.empty() || candidate == preferred;
}

// Probe one bounded inventory before issuing launch permission. A successful
// probe with no pad means an unanswered receiver or a positively refused model.
template<class Pad, class Probe, class Stopped>
bool discoverInitialApex(const std::vector<HidDeviceInfo>& candidates,
                         std::optional<std::size_t> preferred, Probe probe, Stopped stopped,
                         std::optional<Pad>& selected, std::vector<HidDeviceInfo>& peers,
                         std::string& error) {
    const auto visit = [&](std::size_t index) {
        if (stopped()) return false;
        const auto& info = candidates[index];
        auto sameDevice = [&](const HidDeviceInfo& known) {
            return known.path == info.path ||
                   (!info.containerId.empty() && known.containerId == info.containerId);
        };
        if ((selected && sameDevice(selected->info())) ||
            std::any_of(peers.begin(), peers.end(), sameDevice)) return true;
        std::optional<Pad> pad;
        if (!probe(info, pad, error)) return false;
        if (pad) {
            if (selected) peers.push_back(pad->info());
            else selected = std::move(pad);
        }
        return true;
    };
    if (preferred && *preferred < candidates.size() && !visit(*preferred)) return false;
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        if ((!preferred || i != *preferred) && !visit(i)) return false;
    }
    return !stopped();
}

} // namespace asb::cli
