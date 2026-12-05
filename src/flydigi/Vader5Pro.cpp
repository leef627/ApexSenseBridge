#include "flydigi/Vader5Pro.h"

#include <algorithm>
#include <chrono>
#include <sstream>

namespace asb::flydigi::vader5 {
namespace {
using namespace std::chrono_literals;

bool valid(const Frame& f, ReadCommand cmd) noexcept {
    if (f[0] != 0x5A || f[1] != 0xA5 || f[2] != static_cast<unsigned char>(cmd) ||
        f[3] != 1 || f[4] != 0) return false;
    std::uint8_t sum = 0;
    for (std::size_t i = 2; i < f.size() - 1; ++i) sum += f[i];
    return sum == f.back();
}
}

bool isProduct(const HidDeviceInfo& i) noexcept {
    return i.vendorId == kVid && i.productId == kPid;
}
bool isCandidate(const HidDeviceInfo& i) noexcept {
    return isProduct(i) && i.usagePage == 0xFFA0 && i.usage == 1 &&
           i.inputReportLength == kWindowsReportBytes && i.outputReportLength == kWindowsReportBytes;
}

bool query(platform::HidTransport& t, ReadCommand cmd, Frame& frame, Exchange& stats, std::string& error) {
    stats = {};
    if (!isCandidate(t.info())) { error = "Wrong HID collection for Vader 5 Pro"; return false; }
    if (cmd != ReadCommand::Info && cmd != ReadCommand::ActiveSlot && cmd != ReadCommand::Routing) {
        error = "Unsupported Vader read request";
        return false;
    }
    const auto id = static_cast<std::uint8_t>(cmd);
    std::array<std::uint8_t, kWindowsReportBytes> request{0, 0x5A, 0xA5, id, 2, static_cast<std::uint8_t>(id + 2)};
    for (unsigned attempt = 0; attempt < 3; ++attempt) {
        if (!t.writeOutputReport(request, error)) return false;
        ++stats.writes;
        const auto deadline = std::chrono::steady_clock::now() + 350ms;
        while (std::chrono::steady_clock::now() < deadline) {
            std::array<std::uint8_t, kWindowsReportBytes> buffer{};
            std::size_t n = 0;
            auto status = t.readInputReport(buffer, 50ms, n, error);
            if (status == platform::HidReadStatus::Error) return false;
            if (status == platform::HidReadStatus::Timeout) continue;
            ++stats.reports;
            const bool padded = n == buffer.size() && buffer[0] == 0;
            if (!padded && n != frame.size()) { ++stats.malformed; continue; }
            Frame received{};
            std::copy_n(buffer.begin() + (padded ? 1 : 0), received.size(), received.begin());
            if (received[0] != 0x5A || received[1] != 0xA5) { ++stats.malformed; continue; }
            if (received[2] != id) { ++stats.unrelated; continue; }
            if (!valid(received, cmd)) { ++stats.malformed; continue; }
            frame = received;
            return true;
        }
    }
    error = stats.reports == 0 ? "No HID input reports received" : "No valid matching reply";
    return false;
}

std::optional<Info> parseInfo(const Frame& f, std::string& error) {
    if (!valid(f, ReadCommand::Info)) { error = "Invalid GetInfo reply"; return std::nullopt; }
    if (f[5] != kModelType) {
        std::ostringstream out;
        out << "Unsupported device type 0x" << std::hex << static_cast<unsigned>(f[5])
            << " on 37D7:2401 (expected 0x82)";
        error = out.str();
        return std::nullopt;
    }
    return Info{f[6], f[11], static_cast<std::uint16_t>((f[15] << 8) | f[16]),
                static_cast<std::uint16_t>((f[17] << 8) | f[18])};
}

std::optional<std::uint8_t> parseSlot(const Frame& f) noexcept {
    if (!valid(f, ReadCommand::ActiveSlot) || f[5] > 7) return std::nullopt;
    return f[5];
}

std::optional<unsigned> batteryPercent(std::uint8_t raw) noexcept {
    const auto state = raw >> 4, level = raw & 15;
    if (state == 2) return 100;
    if (state > 2 || level > 5) return std::nullopt;
    return static_cast<unsigned>(level * 20);
}

std::string firmwareVersion(std::uint16_t packed) {
    std::ostringstream out;
    out << std::hex << ((packed >> 12) & 15) << '.' << ((packed >> 8) & 15)
        << '.' << ((packed >> 4) & 15) << '.' << (packed & 15);
    return out.str();
}
} // namespace asb::flydigi::vader5
