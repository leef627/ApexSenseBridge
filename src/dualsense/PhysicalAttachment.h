#pragma once

#include "dualsense/VirtualDualSense.h"
#include "dualsense/FeedbackRouter.h"

namespace asb::dualsense {

class PhysicalAttachment final : public VirtualDualSense {
public:
    PhysicalAttachment(VirtualDualSense& backend, FeedbackRouter& feedback)
        : backend_(backend), feedback_(feedback) {}
    ~PhysicalAttachment() override { close(); }
    bool open(std::string& error, FeedbackHandler handler) override {
        if (!backend_.connected()) { error = "Virtual DualSense disconnected"; return false; }
        if (handler) feedback_.attach(std::move(handler));
        attached_ = true;
        return true;
    }
    void close() noexcept override {
        if (!attached_) return;
        feedback_.detach();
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
    FeedbackRouter& feedback_;
    bool attached_ = false;
};
}
