#pragma once

#include "dualsense/VirtualDualSense.h"
#include <mutex>

namespace asb::dualsense {

// An attachment can quiesce output and clear its handler, but only the
// activation owner may close the virtual USB device. Serialize detach with
// in-flight callbacks that refer to controller-specific writers.
class ResidentFeedback {
public:
    using Handler = VirtualDualSense::FeedbackHandler;
    void set(Handler handler) {
        std::lock_guard lock(mutex_);
        handler_ = std::move(handler);
    }
    void route(const DualSenseFeedback& frame) {
        std::lock_guard lock(mutex_);
        if (handler_) handler_(frame);
    }
private:
    std::mutex mutex_;
    Handler handler_;
};

class PhysicalAttachment final : public VirtualDualSense {
public:
    PhysicalAttachment(VirtualDualSense& backend, ResidentFeedback& feedback)
        : backend_(backend), feedback_(feedback) {}
    ~PhysicalAttachment() override { close(); }
    bool open(std::string& error, FeedbackHandler handler) override {
        if (!backend_.connected()) { error = "Virtual DualSense disconnected"; return false; }
        feedback_.set(std::move(handler));
        attached_ = true;
        return true;
    }
    void close() noexcept override {
        if (!attached_) return;
        feedback_.set({});
        std::string ignored;
        backend_.updateInput({}, ignored);
        attached_ = false;
    }
    bool connected() const noexcept override { return attached_ && backend_.connected(); }
    bool updateInput(const DualSenseInputState& state, std::string& error) override {
        return attached_ && backend_.updateInput(state, error);
    }
    VirtualDualSenseStats stats() const override { return backend_.stats(); }
private:
    VirtualDualSense& backend_;
    ResidentFeedback& feedback_;
    bool attached_ = false;
};
}
