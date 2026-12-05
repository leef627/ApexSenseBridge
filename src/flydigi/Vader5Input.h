#pragma once

#include "dualsense/DualSenseInput.h"
#include "flydigi/Vader5Pro.h"

namespace asb::flydigi::vader5 {

bool unpack(std::span<const std::uint8_t> report, Frame &frame) noexcept;
std::optional<dualsense::DualSenseInputState> decodeInput(const Frame &frame, const Info &info);
void applyPower(const Info &info, dualsense::DualSenseInputState &state) noexcept;

// Owns only the raw-data flag that this session enabled.
class RawInputRoute {
  public:
    explicit RawInputRoute(platform::HidTransport &transport) : transport_(transport) {}
    RawInputRoute(const RawInputRoute &) = delete;
    RawInputRoute &operator=(const RawInputRoute &) = delete;
    ~RawInputRoute();
    bool enable(Info &info, std::string &error);
    bool restore(std::string &error);
    bool changed() const noexcept { return armed_; }

  private:
    bool rawStatus(bool &enabled, bool &owned, std::string &error);
    bool setRaw(bool enabled, std::string &error);
    platform::HidTransport &transport_;
    bool armed_ = false;
};
} // namespace asb::flydigi::vader5
