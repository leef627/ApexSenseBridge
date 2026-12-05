#include "flydigi/Vader5Input.h"
#include "platform/XInputMapping.h"
#include <algorithm>
#include <thread>

namespace asb::flydigi::vader5 {
bool unpack(std::span<const std::uint8_t> b, Frame &f) noexcept {
    if (b.size() == kWindowsReportBytes && b[0] == 0)
        b = b.subspan(1);
    if (b.size() != kFrameBytes || b[0] != 0x5a || b[1] != 0xa5)
        return false;
    std::uint8_t sum = 0;
    for (std::size_t i = 2; i < 31; ++i)
        sum += b[i];
    if (sum != b[31])
        return false;
    std::copy(b.begin(), b.end(), f.begin());
    return true;
}

void applyPower(const Info &info, dualsense::DualSenseInputState &state) noexcept {
    if (auto percent = batteryPercent(info.battery))
        state.batteryPercent = static_cast<std::uint8_t>(*percent);
    switch (info.battery >> 4) {
    case 0:
        state.chargeState = dualsense::chargeStatus::kDischarging;
        break;
    case 1:
        state.chargeState = dualsense::chargeStatus::kCharging;
        break;
    case 2:
        state.chargeState = dualsense::chargeStatus::kFull;
        break;
    }
}

std::optional<dualsense::DualSenseInputState> decodeInput(const Frame &f, const Info &info) {
    // The caller has validated the complete frame, including the trailing checksum.
    if (f[2] != 0xef)
        return std::nullopt;
    const auto word = [&](int i) {
        return static_cast<std::int16_t>(f[i] | (static_cast<std::uint16_t>(f[i + 1]) << 8));
    };
    const auto clamp16 = [](int n) {
        return static_cast<std::int16_t>(std::clamp(n, -32768, 32767));
    };
    platform::XInputSnapshot snap{};
    snap.leftX = word(3);
    snap.leftY = word(5);
    snap.rightX = word(7);
    snap.rightY = word(9);
    snap.leftTrigger = f[15];
    snap.rightTrigger = f[16];
    using namespace platform::xinputButton;
    constexpr std::array<std::uint16_t, 8> primary{kDpadUp, kDpadRight, kDpadDown, kDpadLeft,
                                                   kA,      kB,         kBack,     kX};
    constexpr std::array<std::uint16_t, 8> secondary{kY, kStart, kLeftShoulder, kRightShoulder,
                                                     0,  0,      kLeftThumb,    kRightThumb};
    for (unsigned i = 0; i < 8; ++i) {
        if (f[11] & (1u << i))
            snap.buttons |= primary[i];
        if (f[12] & (1u << i))
            snap.buttons |= secondary[i];
    }
    auto state = platform::mapXInputState(snap);
    if (f[14] & 8)
        state.buttons |= dualsense::button::kPs;
    // Firmware 7.2.2.8, receiver 0.4.8.5: labelled front-edge lift, flat left
    // turn and right-grip lift produced +word1, -word0 and -word2 respectively.
    const auto g0 = word(17), g1 = word(19), g2 = word(21);
    if (info.firmware == 0x7228) {
        state.gyroX = g1;
        state.gyroY = clamp16(-int(g0));
        state.gyroZ = clamp16(-int(g2));
    } else {
        // Retain the original SDL-based layout for unmeasured firmware.
        state.gyroX = g0;
        state.gyroY = g2;
        state.gyroZ = clamp16(-int(g1));
    }
    // 4096 counts/g on Vader, 8192 counts/g in VIIPER 0.9 feature report 0x05.
    state.accelX = clamp16(2 * word(23));
    state.accelY = clamp16(2 * word(27));
    state.accelZ = clamp16(-2 * word(25));
    applyPower(info, state);
    return state;
}

bool RawInputRoute::rawStatus(bool &enabled, bool &owned, std::string &error) {
    Frame f{};
    Exchange stats{};
    if (!query(transport_, ReadCommand::Routing, f, stats, error)) {
        error = "GetStatus 0x10: " + error + "; reports=" + std::to_string(stats.reports) +
                " malformed=" + std::to_string(stats.malformed);
        return false;
    }
    if (f[6] > 1) {
        error = "Unknown raw routing status; refusing to change it";
        return false;
    }
    enabled = f[6] == 1;
    // 9 is the permission flag; an owner name starts at 10.
    owned = f[10] != 0 && f[10] != 0xff;
    return true;
}
bool RawInputRoute::setRaw(bool enabled, std::string &error) {
    std::array<std::uint8_t, 33> cmd{
        0, 0x5a, 0xa5, 0x11, 7, 0xff, static_cast<std::uint8_t>(enabled), 0xff, 0xff, 0xff};
    for (unsigned i = 3; i < 10; ++i)
        cmd[10] += cmd[i];
    return transport_.writeOutputReport(cmd, error);
}
bool RawInputRoute::enable(Info &info, std::string &error) {
    Frame frame{};
    Exchange stats{};
    if (!query(transport_, ReadCommand::Info, frame, stats, error)) {
        error = "GetInfo: " + error;
        return false;
    }
    const auto verified = parseInfo(frame, error);
    if (!verified)
        return false;
    info = *verified;
    bool enabled = false, owned = false;
    if (!rawStatus(enabled, owned, error))
        return false;
    if (enabled)
        return true;
    if (owned) {
        error = "Raw input is off and the device reports another owner";
        return false;
    }
    armed_ = true;
    return setRaw(true, error);
}
bool RawInputRoute::restore(std::string &error) {
    if (!armed_)
        return true;
    for (int i = 0; i < 3; ++i) {
        bool enabled = false, owned = false;
        if (!rawStatus(enabled, owned, error))
            continue;
        if (!enabled) {
            armed_ = false;
            return true;
        }
        if (owned) {
            error = "Another owner took over raw routing";
            return false;
        }
        if (!setRaw(false, error))
            continue;
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        if (rawStatus(enabled, owned, error) && !enabled) {
            armed_ = false;
            return true;
        }
    }
    if (error.empty())
        error = "Could not confirm the original raw-data flag";
    return false;
}
RawInputRoute::~RawInputRoute() {
    if (armed_) {
        std::string ignored;
        restore(ignored);
    }
}
} // namespace asb::flydigi::vader5
