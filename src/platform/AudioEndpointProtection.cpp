#include "platform/AudioEndpointProtection.h"

#include <algorithm>
#include <cwctype>
#include <string>

namespace asb::platform {
namespace {

std::wstring upperAscii(std::wstring_view value) {
    std::wstring result(value);
    for (auto& character : result) {
        character = static_cast<wchar_t>(std::towupper(character));
    }
    return result;
}

bool sameId(std::wstring_view a, std::wstring_view b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](wchar_t x, wchar_t y) {
        return std::towupper(x) == std::towupper(y);
    });
}

} // namespace

const char* audioDefaultProtectionStatusName(
    AudioDefaultProtectionStatus status) noexcept {
    switch (status) {
    case AudioDefaultProtectionStatus::NotCaptured:
        return "not-captured";
    case AudioDefaultProtectionStatus::Unchanged:
        return "unchanged";
    case AudioDefaultProtectionStatus::Restored:
        return "restored";
    case AudioDefaultProtectionStatus::VirtualEndpointNotObserved:
        return "virtual-endpoint-not-observed";
    case AudioDefaultProtectionStatus::Failed:
        return "failed";
    }
    return "unknown";
}

const char* hapticAudioFormatStatusName(HapticAudioFormatStatus status) noexcept {
    switch (status) {
    case HapticAudioFormatStatus::NotRequested: return "not-requested";
    case HapticAudioFormatStatus::NotObserved: return "not-observed";
    case HapticAudioFormatStatus::Unknown: return "unknown";
    case HapticAudioFormatStatus::Quadraphonic: return "quadraphonic";
    case HapticAudioFormatStatus::NeedsConfiguration: return "needs-quadraphonic-configuration";
    }
    return "unknown";
}

HapticAudioFormatStatus classifyHapticAudioFormat(
    std::uint16_t channels, std::uint32_t channelMask,
    std::uint32_t physicalSpeakerMask) noexcept {
    constexpr std::uint32_t kQuadraphonic = 0x33; // FL/FR/BL/BR, in PCM channel order.
    if (channels == 0) return HapticAudioFormatStatus::Unknown;
    if (channels != 4) return HapticAudioFormatStatus::NeedsConfiguration;
    if (channelMask == 0) return HapticAudioFormatStatus::Unknown;
    if (channelMask != kQuadraphonic ||
        (physicalSpeakerMask != 0 && physicalSpeakerMask != kQuadraphonic)) {
        return HapticAudioFormatStatus::NeedsConfiguration;
    }
    return HapticAudioFormatStatus::Quadraphonic;
}

namespace detail {

bool AudioEndpointSnapshot::wasActive(std::wstring_view id) const {
    return std::any_of(activeIds.begin(), activeIds.end(),
                       [id](const auto& original) { return sameId(id, original); });
}

bool AudioEndpointSnapshot::isNewDualSense(const AudioEndpoint& endpoint) const {
    return !wasActive(endpoint.id) &&
           matchesVirtualDualSenseAudioIdentity(endpoint.instanceId, endpoint.friendlyName);
}

const std::wstring* AudioEndpointSnapshot::restoreTarget(
    std::size_t role, std::wstring_view current, std::span<const AudioEndpoint> active) const {
    const auto& previous = defaults.at(role);
    if (previous.empty() || current.empty() || wasActive(current)) return nullptr;
    if (sameId(current, previous)) return nullptr;
    bool redirected = false;
    bool available = false;
    for (const auto& endpoint : active) {
        if (sameId(endpoint.id, current)) redirected = isNewDualSense(endpoint);
        if (sameId(endpoint.id, previous)) available = true;
    }
    return redirected && available ? &previous : nullptr;
}

bool matchesVirtualDualSenseAudioIdentity(
    std::wstring_view deviceInstanceId,
    std::wstring_view friendlyName) noexcept {
    const auto instance = upperAscii(deviceInstanceId);
    if (instance.find(L"VID_054C&PID_0CE6&MI_00") != std::wstring::npos) {
        return true;
    }

    // Some Windows audio endpoint property stores omit the USB instance ID.
    // The caller also requires the endpoint to be new relative to the snapshot,
    // so this fallback cannot select an already-connected physical controller.
    return upperAscii(friendlyName) == L"WIRELESS CONTROLLER";
}

} // namespace detail
} // namespace asb::platform
