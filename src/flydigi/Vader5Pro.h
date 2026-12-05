#pragma once

#include "platform/HidTransport.h"

#include <array>
#include <optional>
#include <string_view>

namespace asb::flydigi::vader5 {

inline constexpr std::string_view kModel = "vader5pro";
inline constexpr std::uint16_t kVid = 0x37D7, kPid = 0x2401;
inline constexpr std::uint8_t kModelType = 0x82;
inline constexpr std::size_t kFrameBytes = 32, kWindowsReportBytes = 33;

// A verified Vader gets its own input session; it is never an APEX motor target.
struct Capabilities {
    bool identity = true;
    bool batteryStatus = true;
    bool readActiveSlot = true;
    bool virtualInput = true;
    bool motion = true;
    bool switchSlot = false;
    bool lightbar = false;
    bool reattach = false;
    bool forceTriggers = false;
    bool hapticOutput = false;
};
inline constexpr Capabilities kCapabilities{};

bool isProduct(const HidDeviceInfo& info) noexcept;
bool isCandidate(const HidDeviceInfo& info) noexcept;

struct Info {
    std::uint8_t connection = 0, battery = 0;
    std::uint16_t firmware = 0, receiverFirmware = 0;
};
enum class ReadCommand : std::uint8_t { Info = 0x01, Routing = 0x10, ActiveSlot = 0xA1 };
struct Exchange {
    unsigned writes = 0, reports = 0, unrelated = 0, malformed = 0;
};
using Frame = std::array<std::uint8_t, kFrameBytes>;
bool query(platform::HidTransport& transport, ReadCommand cmd, Frame& frame,
           Exchange& stats, std::string& error);
std::optional<Info> parseInfo(const Frame& frame, std::string& error);
std::optional<std::uint8_t> parseSlot(const Frame& frame) noexcept;
std::optional<unsigned> batteryPercent(std::uint8_t battery) noexcept;
std::string firmwareVersion(std::uint16_t packed);

} // namespace asb::flydigi::vader5
