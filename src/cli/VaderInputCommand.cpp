#include "cli/Commands.h"
#include "cli/CommandSupport.h"
#include "flydigi/Vader5Input.h"
#include "platform/AudioEndpointProtection.h"
#include "platform/PhysicalControllerIsolation.h"
#include "platform/SessionControl.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <iostream>

namespace asb::cli {
namespace {
namespace v = flydigi::vader5;
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

struct Summary {
    unsigned long long frames = 0;
    int peakLT = 0, peakRT = 0, both = 0;
    unsigned buttons = 0, dpad = 0;
    std::array<int, 3> gyro{};
    std::array<int, 4> stickTravel{};
    std::array<int, 3> accel{};
    void observe(const dualsense::DualSenseInputState &s) {
        ++frames;
        buttons |= s.buttons;
        dpad |= s.dpad;
        peakLT = std::max<int>(peakLT, s.l2);
        peakRT = std::max<int>(peakRT, s.r2);
        both = std::max<int>(both, std::min(s.l2, s.r2));
        const int axes[]{s.gyroX, s.gyroY, s.gyroZ};
        const int gravity[]{s.accelX, s.accelY, s.accelZ};
        const int sticks[]{s.lx, s.ly, s.rx, s.ry};
        for (int i = 0; i < 3; ++i) {
            gyro[i] = std::max(gyro[i], std::abs(axes[i]));
            accel[i] = std::max(accel[i], std::abs(gravity[i]));
        }
        for (int i = 0; i < 4; ++i)
            stickTravel[i] = std::max(stickTravel[i], std::abs(sticks[i] - 128));
    }
    void print(const char *label) const {
        std::cout << label << " reports=" << frames << " gyro_abs_peak=" << gyro[0] << ','
                  << gyro[1] << ',' << gyro[2] << " accel_abs_peak=" << accel[0] << ',' << accel[1]
                  << ',' << accel[2] << " stick_travel=" << stickTravel[0] << ',' << stickTravel[1]
                  << ',' << stickTravel[2] << ',' << stickTravel[3] << " LT=" << peakLT
                  << " RT=" << peakRT << " simultaneous=" << both << " buttons=0x" << std::hex
                  << buttons << " dpad=0x" << dpad << std::dec << '\n';
    }
};
int fail(std::string_view s) {
    std::cerr << s << '\n';
    return 1;
}

bool observeVirtual(platform::HidTransport &transport, Summary &stats, std::string &error) {
    std::vector<std::uint8_t> b(transport.info().inputReportLength);
    std::size_t n = 0;
    const auto status = transport.readInputReport(b, 1ms, n, error);
    if (status == platform::HidReadStatus::Error)
        return false;
    if (status == platform::HidReadStatus::Data && n >= 32 && b[0] == 1) {
        dualsense::DualSenseInputState s{};
        s.lx = b[1];
        s.ly = b[2];
        s.rx = b[3];
        s.ry = b[4];
        s.l2 = b[5];
        s.r2 = b[6];
        s.buttons = (b[8] & 0xf0) | (b[9] << 8) | (b[10] & 7);
        constexpr std::array<int, 9> hats{1, 9, 8, 10, 2, 6, 4, 5, 0};
        s.dpad = hats[std::min<int>(8, b[8] & 15)];
        const auto w = [&](int i) { return static_cast<std::int16_t>(b[i] | (b[i + 1] << 8)); };
        s.gyroX = w(16);
        s.gyroY = w(18);
        s.gyroZ = w(20);
        s.accelX = w(22);
        s.accelY = w(24);
        s.accelZ = w(26);
        stats.observe(s);
    }
    return true;
}

int capture(platform::HidTransport &hid, v::Info id, bool forward, bool verify, bool stream,
            unsigned seconds, const std::function<bool()> &stopped) {
    std::string error;
    Summary physical, observed;
    unsigned invalid = 0;
    const auto readState = [&](dualsense::DualSenseInputState &state) {
        std::array<std::uint8_t, 33> bytes{};
        std::size_t n = 0;
        const auto status = hid.readInputReport(bytes, 40ms, n, error);
        if (status != platform::HidReadStatus::Data)
            return status;
        v::Frame f{};
        if (n > bytes.size() || !v::unpack(std::span(bytes).first(n), f)) {
            ++invalid;
            return platform::HidReadStatus::Timeout;
        }
        if (f[2] == 1) {
            std::string ignored;
            if (auto updated = v::parseInfo(f, ignored))
                id = *updated;
        }
        if (auto decoded = v::decodeInput(f, id)) {
            state = *decoded;
            physical.observe(state);
            return platform::HidReadStatus::Data;
        }
        return platform::HidReadStatus::Timeout;
    };
    dualsense::DualSenseInputState state{};
    auto limit = Clock::now() + 2s;
    while (!physical.frames && Clock::now() < limit && !stopped())
        if (readState(state) == platform::HidReadStatus::Error)
            return fail(error);
    if (!physical.frames)
        return fail("No checksum-valid Vader 0xEF input within 2 s");
    platform::VirtualDualSenseAudioEndpointProtection audio;
    platform::TemporaryPhysicalControllerIsolation isolation;
    std::unique_ptr<dualsense::VirtualDualSense> pad;
    flydigi::TransportPtr monitor;
    if (forward) {
        const auto before = snapshotDualSensePaths();
        bool captured = audio.capture(error);
        dualsense::VirtualDualSenseOptions opt{};
        opt.backend = dualsense::VirtualDualSenseBackend::Integrated;
        pad = dualsense::createVirtualDualSense(opt);
        if (!pad->open(error))
            return fail(error);
        if (captured && !audio.protectAfterVirtualDualSenseStart(2000ms, error))
            std::cerr << "Audio endpoint protection: " << error << '\n';
        if (!pad->updateInput({}, error))
            return fail(error);
        auto fw = readNewVirtualDualSenseFirmware(before, 2000ms, error);
        if (!fw || !fw->deviceInfo)
            return fail("Virtual DualSense readiness failed: " + error);
        if (verify) {
            monitor.reset(platform::createHidTransport(*fw->deviceInfo, error));
            if (!monitor)
                return fail(error);
        }
        if (!isolation.activate(hid.info(), "", std::nullopt, error, stopped))
            return fail("Vader isolation: " + error);
        std::cout << "Virtual DualSense ready: " << pad->stats().backendVersion
                  << " (Vader input only)\n";
    }
    std::cout << "Vader input ready. Press Ctrl+C to finish." << std::endl;
    const auto start = Clock::now();
    auto last = start, lastPrint = start - 1s, nextPower = start + 30s;
    int rc = 0;
    while (!stopped() && (!seconds || Clock::now() - start < std::chrono::seconds(seconds))) {
        auto status = readState(state);
        if (status == platform::HidReadStatus::Error) {
            rc = fail(error);
            break;
        }
        auto now = Clock::now();
        if (pad && !pad->connected()) {
            rc = fail("Virtual DualSense disconnected");
            break;
        }
        if (status == platform::HidReadStatus::Data) {
            last = now;
            if (pad && !pad->updateInput(state, error)) {
                rc = fail(error);
                break;
            }
            if (stream && now - lastPrint >= 50ms) {
                std::cout << "GYRO:" << state.gyroX << ',' << state.gyroY << ',' << state.gyroZ
                          << " ACCEL:" << state.accelX << ',' << state.accelY << ',' << state.accelZ
                          << " LT:" << unsigned(state.l2) << " RT:" << unsigned(state.r2) << '\n';
                lastPrint = now;
            }
        } else if (now - last >= 2s) {
            rc = fail("Vader raw stream lost");
            break;
        }
        if (monitor && !observeVirtual(*monitor, observed, error)) {
            rc = fail(error);
            break;
        }
        if (now >= nextPower) {
            // Replies are decoded by readState alongside the operator reports.
            const std::array<std::uint8_t, 33> info{0, 0x5a, 0xa5, 1, 2, 3};
            if (!hid.writeOutputReport(info, error)) {
                rc = fail(error);
                break;
            }
            nextPower = now + 30s;
        }
    }
    physical.print("Vader");
    if (verify)
        observed.print("Windows virtual HID");
    std::cout << "invalid_frames=" << invalid << '\n';
    if (verify && !observed.frames)
        rc = fail("No virtual HID input reports observed");
    monitor.reset();
    if (pad) {
        pad->updateInput({}, error);
        pad->close();
    }
    if (isolation.active() && !isolation.restore(error))
        rc = fail("HidHide restore: " + error);
    return rc;
}
} // namespace

int commandVaderInput(int argc, char **argv) {
    bool forward = false, verify = false, stream = false;
    unsigned seconds = 0;
    for (int i = 2; i < argc; ++i) {
        const std::string_view a = argv[i];
        if (a == "--virtual")
            forward = true;
        else if (a == "--stream")
            stream = true;
        else if (a == "--verify")
            verify = true;
        else if (a == "--seconds" && ++i < argc) {
            const std::string_view v = argv[i];
            auto [p, ec] = std::from_chars(v.data(), v.data() + v.size(), seconds);
            if (ec != std::errc{} || p != v.data() + v.size() || seconds < 1 || seconds > 86400)
                return fail("Invalid duration (1..86400 seconds)");
        } else
            return fail("Usage: vader-input [--virtual] [--verify] [--stream] [--seconds N]");
    }
    if (verify && !forward)
        return fail("--verify requires --virtual");
    std::string error;
    auto owner = platform::createGlobalSessionStop(error);
    if (!owner)
        return fail(error);
    const auto stop = [&] { return owner->stopRequested() || g_stopRequested.load(); };
    auto candidates = orderedCandidates(error);
    std::erase_if(candidates, [](const auto &i) { return !v::isCandidate(i); });
    if (candidates.size() != 1)
        return fail("Expected exactly one Vader 5 Pro candidate, found " +
                    std::to_string(candidates.size()));
    flydigi::TransportPtr hid(platform::createHidTransport(candidates.front(), error));
    if (!hid)
        return fail(error);
    v::Info id{};
    v::RawInputRoute route(*hid);
    const bool ok = route.enable(id, error);
    if (!ok)
        std::cerr << "Vader raw routing: " << error << '\n';
    else
        std::cout << "Verified Vader 5 Pro fw=" << v::firmwareVersion(id.firmware)
                  << " raw_route_changed=" << route.changed() << '\n';
    const int rc = ok ? capture(*hid, id, forward, verify, stream, seconds, stop) : 1;
    if (!route.restore(error))
        return fail("Could not restore original raw route: " + error);
    std::cout << "Raw routing cleanup complete.\n";
    return rc;
}
} // namespace asb::cli
