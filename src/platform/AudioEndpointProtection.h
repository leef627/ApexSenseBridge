#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace asb::platform {

enum class AudioDefaultProtectionStatus {
    NotCaptured,
    Unchanged,
    Restored,
    VirtualEndpointNotObserved,
    Failed,
};

[[nodiscard]] const char* audioDefaultProtectionStatusName(
    AudioDefaultProtectionStatus status) noexcept;

enum class HapticAudioFormatStatus {
    NotRequested,
    NotObserved,
    Unknown,
    Quadraphonic,
    NeedsConfiguration,
};

struct HapticAudioFormat {
    HapticAudioFormatStatus status = HapticAudioFormatStatus::NotRequested;
    std::uint16_t channels = 0;
    std::uint32_t channelMask = 0;
    std::uint32_t physicalSpeakerMask = 0;
};

[[nodiscard]] const char* hapticAudioFormatStatusName(HapticAudioFormatStatus status) noexcept;
[[nodiscard]] HapticAudioFormatStatus classifyHapticAudioFormat(
    std::uint16_t channels, std::uint32_t channelMask,
    std::uint32_t physicalSpeakerMask) noexcept;

// Takes a snapshot before VIIPER creates its virtual DualSense, then restores
// only playback and recording roles redirected to the new controller endpoints.
// The endpoint itself stays enabled so games can continue to send haptic audio.
class VirtualDualSenseAudioEndpointProtection {
public:
    VirtualDualSenseAudioEndpointProtection();
    ~VirtualDualSenseAudioEndpointProtection();

    VirtualDualSenseAudioEndpointProtection(
        const VirtualDualSenseAudioEndpointProtection&) = delete;
    VirtualDualSenseAudioEndpointProtection& operator=(
        const VirtualDualSenseAudioEndpointProtection&) = delete;

    bool capture(std::string& error) noexcept;
    bool protectAfterVirtualDualSenseStart(
        std::chrono::milliseconds timeout, std::string& error,
        bool inspectHapticFormat = false) noexcept;

    [[nodiscard]] bool captured() const noexcept;
    [[nodiscard]] AudioDefaultProtectionStatus status() const noexcept;
    [[nodiscard]] std::size_t restoredRoles() const noexcept;
    [[nodiscard]] std::wstring virtualRenderEndpointId() const;
    [[nodiscard]] HapticAudioFormat hapticFormat() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

namespace detail {

struct AudioEndpoint {
    std::wstring id;
    std::wstring instanceId;
    std::wstring friendlyName;
};

// One snapshot per direction. Keep the original (opaque) ID for Windows writes.
struct AudioEndpointSnapshot {
    std::array<std::wstring, 3> defaults{};
    std::vector<std::wstring> activeIds;

    [[nodiscard]] bool wasActive(std::wstring_view id) const;
    [[nodiscard]] bool isNewDualSense(const AudioEndpoint& endpoint) const;
    [[nodiscard]] const std::wstring* restoreTarget(
        std::size_t role, std::wstring_view current,
        std::span<const AudioEndpoint> active) const;
};

// Kept platform-independent so the strict virtual-audio identity guard can be
// unit-tested without reading or changing the machine's audio configuration.
[[nodiscard]] bool matchesVirtualDualSenseAudioIdentity(
    std::wstring_view deviceInstanceId,
    std::wstring_view friendlyName) noexcept;

} // namespace detail

} // namespace asb::platform
