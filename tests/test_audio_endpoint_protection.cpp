#ifdef NDEBUG
#undef NDEBUG
#endif

#include "platform/AudioEndpointProtection.h"

#include <cassert>

static void testDefaultRoles() {
    using namespace asb::platform::detail;
    const AudioEndpoint virtualMic{
        L"New-Mic", L"USB\\VID_054C&PID_0CE6&MI_00\\virtual", L"Headset Microphone"};
    const AudioEndpoint oldPad{L"Old-Pad", virtualMic.instanceId, L""};
    const AudioEndpoint other{L"Other", L"USB\\VID_1234&PID_5678&MI_00", L"USB microphone"};
    const AudioEndpoint mic{L"mic-a", {}, {}};
    const AudioEndpoint headset{L"mic-b", {}, {}};
    const AudioEndpointSnapshot recording{
        {L"Mic-A", L"Mic-A", L"Mic-B"}, {L"Mic-A", L"Mic-B", L"old-pad"}};
    const std::array active{mic, headset, oldPad, other, virtualMic};

    // A late microphone arrival must still restore the individual recording
    // roles, preserving a separate communications device and exact ID casing.
    assert(!recording.restoreTarget(0, L"new-mic", std::array{mic, headset}));
    assert(recording.isNewDualSense(virtualMic));
    assert(!recording.isNewDualSense(oldPad));
    for (std::size_t role = 0; role < recording.defaults.size(); ++role) {
        assert(recording.restoreTarget(role, L"NEW-MIC", active) == &recording.defaults[role]);
        assert(!recording.restoreTarget(role, recording.defaults[role], active));
        assert(!recording.restoreTarget(role, L"Old-Pad", active));
        assert(!recording.restoreTarget(role, L"Other", active));
        assert(!recording.restoreTarget(role, L"", active));
    }
    // Don't undo a user's choice or send Windows to an unplugged microphone.
    assert(!recording.restoreTarget(0, headset.id, active));
    assert(!recording.restoreTarget(2, virtualMic.id, std::array{mic, virtualMic}));
    assert(!AudioEndpointSnapshot{}.restoreTarget(0, virtualMic.id, active));

    const AudioEndpoint speakers{L"speakers", {}, {}};
    const AudioEndpoint virtualSpeakers{L"pad-out", virtualMic.instanceId, L""};
    const AudioEndpointSnapshot playback{{L"Speakers", L"", L""}, {L"Speakers"}};
    const std::array outputs{speakers, virtualSpeakers};
    assert(playback.restoreTarget(0, virtualSpeakers.id, outputs) == &playback.defaults[0]);
    assert(!playback.restoreTarget(1, virtualSpeakers.id, outputs));
    assert(!playback.restoreTarget(0, virtualMic.id, outputs));
    assert(!recording.restoreTarget(0, virtualSpeakers.id, active));
}

int main() {
    using namespace asb::platform;
    testDefaultRoles();
    assert(classifyHapticAudioFormat(4, 0x33, 0x33) == HapticAudioFormatStatus::Quadraphonic);
    assert(classifyHapticAudioFormat(4, 0x33, 0) == HapticAudioFormatStatus::Quadraphonic);
    assert(classifyHapticAudioFormat(2, 0x03, 0x03) == HapticAudioFormatStatus::NeedsConfiguration);
    assert(classifyHapticAudioFormat(4, 0x33, 0x03) == HapticAudioFormatStatus::NeedsConfiguration);
    assert(classifyHapticAudioFormat(4, 0x0F, 0x0F) == HapticAudioFormatStatus::NeedsConfiguration);
    assert(classifyHapticAudioFormat(6, 0x3F, 0x3F) == HapticAudioFormatStatus::NeedsConfiguration);
    assert(classifyHapticAudioFormat(0, 0, 0) == HapticAudioFormatStatus::Unknown);
    assert(classifyHapticAudioFormat(4, 0, 0) == HapticAudioFormatStatus::Unknown);
    using asb::platform::detail::matchesVirtualDualSenseAudioIdentity;

    assert(matchesVirtualDualSenseAudioIdentity(
        L"USB\\VID_054C&PID_0CE6&MI_00\\3&253044F8&0&0000", L""));
    assert(matchesVirtualDualSenseAudioIdentity(
        L"usb\\vid_054c&pid_0ce6&mi_00\\virtual", L""));
    assert(matchesVirtualDualSenseAudioIdentity(L"", L"Wireless Controller"));
    assert(matchesVirtualDualSenseAudioIdentity(L"", L"wireless controller"));

    assert(!matchesVirtualDualSenseAudioIdentity(
        L"USB\\VID_054C&PID_0CE6&MI_03\\virtual", L""));
    assert(!matchesVirtualDualSenseAudioIdentity(
        L"USB\\VID_1234&PID_5678&MI_00\\speakers", L"Speakers"));
    return 0;
}
