#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "platform/SessionControl.h"
#include "platform/SessionTuning.h"

#include <atomic>
#include <algorithm>
#include <iterator>
#include <memory>
#include <new>
#include <string>

namespace asb::platform {
namespace {

std::uint32_t loadField(std::uint32_t& field) noexcept {
    return std::atomic_ref<std::uint32_t>(field).load(std::memory_order_relaxed);
}

void storeField(std::uint32_t& field, std::uint32_t value) noexcept {
    std::atomic_ref<std::uint32_t>(field).store(value, std::memory_order_relaxed);
}

// Append the controller picker to the existing tuning mapping. Old clients
// continue to use the original 128-byte view. The choice IDs belong to this
// session and are never reused when a controller disappears and returns.
struct SharedSession {
    SessionTuningBlock tuning;
    std::uint32_t pickerMagic = 0;
    std::uint32_t requestedId = 0;
    std::uint32_t rosterSequence = 0;
    std::uint32_t activeId = 0;
    std::uint32_t rosterLength = 0;
    wchar_t roster[32768]{};
};
static_assert(offsetof(SharedSession, pickerMagic) == 128);
static_assert(sizeof(wchar_t) == 2);

class WindowsSessionTuning final : public SessionTuning {
public:
    WindowsSessionTuning(HANDLE mapping, SharedSession* block) noexcept
        : mapping_(mapping), block_(block) {}

    ~WindowsSessionTuning() override {
        if (block_) UnmapViewOfFile(block_);
        if (mapping_) CloseHandle(mapping_);
    }

    [[nodiscard]] bool poll(SessionTuningRequest& request) noexcept override {
        std::atomic_ref<std::uint32_t> sequence(block_->tuning.request.sequence);
        const auto before = sequence.load(std::memory_order_acquire);
        if (before == lastSequence_ || (before & 1U) != 0U) return false;

        SessionTuningRequest copy{};
        auto& source = block_->tuning.request;
        copy.triggerStrengthPercent = loadField(source.triggerStrengthPercent);
        copy.vibrationStrengthPercent = loadField(source.vibrationStrengthPercent);
        copy.gripMute = loadField(source.gripMute);
        copy.triggerEffectsOff = loadField(source.triggerEffectsOff);
        copy.touchpadProfile = loadField(source.touchpadProfile);
        copy.apexProfileSlot = loadField(source.apexProfileSlot);
        copy.attachmentId = loadField(source.attachmentId);
        std::atomic_thread_fence(std::memory_order_acquire);
        if (sequence.load(std::memory_order_relaxed) != before) return false;

        copy.sequence = before;
        lastSequence_ = before;
        // The same virtual device can outlive a physical controller or a switch.
        if (copy.attachmentId && copy.attachmentId != loadField(block_->tuning.applied.attachmentId))
            return false;
        request = copy;
        return true;
    }

    void publishControllers(std::uint32_t activeId,
                            const std::vector<VerifiedControllerChoice>& choices) override {
        std::wstring roster;
        for (const auto& choice : choices) {
            if (choice.path.find_first_of(L"\r\n\t") != std::wstring::npos) continue;
            const auto row = std::to_wstring(choice.id) + L"\t" +
                             std::to_wstring(choice.model) + L"\t" + choice.path + L"\n";
            if (roster.size() + row.size() > std::size(block_->roster)) break;
            roster += row;
        }
        std::atomic_ref sequence(block_->rosterSequence);
        sequence.fetch_add(1, std::memory_order_acq_rel);
        std::copy(roster.begin(), roster.end(), block_->roster);
        storeField(block_->activeId, activeId);
        storeField(block_->rosterLength, static_cast<std::uint32_t>(roster.size()));
        sequence.fetch_add(1, std::memory_order_release);
        storeField(block_->pickerMagic, 0x314B4350U); // PCK1
    }

    std::uint32_t takeControllerRequest() noexcept override {
        return std::atomic_ref(block_->requestedId).exchange(0);
    }

    void publishApplied(const SessionTuningApplied& applied) noexcept override {
        auto& target = block_->tuning.applied;
        std::atomic_ref<std::uint32_t> sequence(target.sequence);
        const auto odd = (sequence.load(std::memory_order_relaxed) | 1U);
        sequence.store(odd, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_release);
        storeField(target.requestSequence, applied.requestSequence);
        storeField(target.triggerStrengthPercent, applied.triggerStrengthPercent);
        storeField(target.vibrationStrengthPercent, applied.vibrationStrengthPercent);
        storeField(target.gripMute, applied.gripMute);
        storeField(target.triggerEffectsOff, applied.triggerEffectsOff);
        storeField(target.touchpadProfile, applied.touchpadProfile);
        storeField(target.apexProfileSlot, applied.apexProfileSlot);
        storeField(target.sampleRateHz, applied.sampleRateHz);
        storeField(target.controllerModel, applied.controllerModel);
        storeField(target.attachmentId, applied.attachmentId);
        sequence.store(odd + 1U, std::memory_order_release);
    }

private:
    HANDLE mapping_ = nullptr;
    SharedSession* block_ = nullptr;
    std::uint32_t lastSequence_ = 0;
};

} // namespace

std::unique_ptr<SessionTuning> createSessionTuning(std::string_view token, std::string& error) {
    if (!isValidSessionToken(token)) {
        error = "Session tuning requires a valid session token.";
        return nullptr;
    }
    const auto narrow = sessionTuningMappingName(token);
    const std::wstring name(narrow.begin(), narrow.end());
    HANDLE mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                        static_cast<DWORD>(sizeof(SharedSession)),
                                        name.c_str());
    if (!mapping) {
        error = "CreateFileMappingW(session tuning) failed with Windows error " +
                std::to_string(GetLastError()) + '.';
        return nullptr;
    }
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mapping);
        error = "The session tuning mapping already exists.";
        return nullptr;
    }
    void* view = MapViewOfFile(mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0,
                               sizeof(SharedSession));
    if (!view) {
        error = "MapViewOfFile(session tuning) failed with Windows error " +
                std::to_string(GetLastError()) + '.';
        CloseHandle(mapping);
        return nullptr;
    }
    auto* block = new (view) SharedSession{};
    return std::make_unique<WindowsSessionTuning>(mapping, block);
}

} // namespace asb::platform
