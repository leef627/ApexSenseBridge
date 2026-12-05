#ifdef NDEBUG
#undef NDEBUG
#endif
#include "flydigi/Vader5Pro.h"
#include "flydigi/Apex5Device.h"
#include "diagnostics/HidDiagnostics.h"

#include <algorithm>
#include <cassert>
#include <deque>
#include <vector>
#include <thread>

namespace v = asb::flydigi::vader5;
using Bytes = std::vector<std::uint8_t>;
using namespace std::chrono_literals;

class ReadOnlyDevice final : public asb::platform::HidTransport {
public:
    asb::HidDeviceInfo hid{};
    std::deque<Bytes> input;
    std::vector<Bytes> output;
    bool isOpen() const noexcept override { return true; }
    const asb::HidDeviceInfo& info() const noexcept override { return hid; }
    bool writeOutputReport(std::span<const std::uint8_t> bytes, std::string&) override {
        output.emplace_back(bytes.begin(),bytes.end()); return true;
    }
    asb::platform::HidReadStatus readInputReport(std::span<std::uint8_t> dest,
        std::chrono::milliseconds wait, std::size_t& n, std::string&) override {
        n = 0;
        if (input.empty()) {
            std::this_thread::sleep_for(wait);
            return asb::platform::HidReadStatus::Timeout;
        }
        auto b = input.front(); input.pop_front();
        std::copy(b.begin(), b.end(), dest.begin()); n=b.size();
        return asb::platform::HidReadStatus::Data;
    }
};

int main() {
    ReadOnlyDevice fake;
    auto& h=fake.hid;
    h.vendorId=v::kVid; h.productId=v::kPid; h.usagePage=0xffa0; h.usage=1;
    h.inputReportLength=h.outputReportLength=33;
    assert(v::isCandidate(h));
    for(auto other : {0x2502,0x2501,0x6001}){auto i=h;i.productId=other;assert(!v::isCandidate(i));}
    auto other=h;other.usagePage=0xffee;assert(!v::isCandidate(other));
    other=h;other.usage=2;assert(!v::isCandidate(other));
    other=h;other.inputReportLength=32;assert(!v::isCandidate(other));
    // A published dongle GetInfo capture (firmware 7.2.2.1).
    v::Frame f{0x5a,0xa5,0x01,1,0,0x82,1,0,0,0,0,5,0x45,1,0,0x72,0x21,4,0x83,0x36,5,0,0,0,0,0,0,0x10,0x43,0x27,0,0x9f};
    auto seal=[](v::Frame& b){b.back()=0;for(std::size_t i=2;i<31;++i)b.back()+=b[i];};
    std::string error;
    auto id=v::parseInfo(f,error);assert(id && v::firmwareVersion(id->firmware)=="7.2.2.1" && id->receiverFirmware==0x0483);
    auto bad=f;bad[31]^=1;assert(!v::parseInfo(bad,error));
    auto unknown=f;unknown[5]=0x80;seal(unknown);assert(!v::parseInfo(unknown,error));
    auto part=f;part[3]=2;seal(part);assert(!v::parseInfo(part,error));
    assert(v::batteryPercent(0x02)==40 && v::batteryPercent(0x13)==60 && v::batteryPercent(0x25)==100);
    assert(!v::batteryPercent(0xff));
    v::Frame slot{};slot[0]=0x5a;slot[1]=0xa5;slot[2]=0xa1;slot[3]=1;slot[5]=7;seal(slot);
    assert(v::parseSlot(slot)==7);
    slot[5]=8;seal(slot);assert(!v::parseSlot(slot));
    auto unrelated=f;unrelated[2]=0xef;seal(unrelated);
    Bytes padded{0};padded.insert(padded.end(),f.begin(),f.end());
    fake.input={Bytes(unrelated.begin(),unrelated.end()),Bytes(bad.begin(),bad.end()),padded};
    v::Exchange stats{};
    v::Frame result{};assert(v::query(fake,v::ReadCommand::Info,result,stats,error));
    assert(stats.writes==1&&stats.reports==3&&stats.unrelated==1&&stats.malformed==1&&result==f);
    Bytes request(33);request[1]=0x5a;request[2]=0xa5;request[3]=1;request[4]=2;request[5]=3;
    assert(fake.output.size()==1&&fake.output.front()==request);
    assert(!v::query(fake,v::ReadCommand::Info,result,stats,error)&&stats.writes==3&&stats.reports==0);
    auto* observer=new ReadOnlyDevice();observer->hid=h;
    asb::flydigi::Apex5Device device{asb::flydigi::TransportPtr(observer)};
    assert(!device.verifyIdentity(error) && !device.identity() && observer->output.empty());
    assert(!device.clearAll(error) && !device.setRumble(100,100,error) && observer->output.empty());
    auto chosen=asb::diagnostics::firstVerifiedCandidate(2,[&](std::size_t i){return i==0?device.verifyIdentity(error):true;},[]{return false;});
    assert(chosen && *chosen==1 && observer->output.empty());
}
