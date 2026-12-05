#ifdef NDEBUG
#undef NDEBUG
#endif
#include "flydigi/Vader5Pro.h"
#include "flydigi/Vader5Input.h"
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
    v::Frame ef{};ef[0]=0x5a;ef[1]=0xa5;ef[2]=0xef;
    auto put=[&](int i,int x){auto bits=static_cast<std::uint16_t>(x);ef[i]=bits&255;ef[i+1]=bits>>8;};
    put(3,32767);put(5,32767);put(7,-32768);put(9,-32768);
    ef[11]=0x13;ef[12]=0x0c;ef[14]=8;ef[15]=190;ef[16]=210;
    put(17,1300);put(19,-32768);put(21,-600);put(23,512);put(25,-768);put(27,4096);
    seal(ef);
    v::Frame parsed{};assert(v::unpack(ef,parsed));
    auto state=v::decodeInput(parsed,*id);assert(state);
    assert(state->lx==255 && state->ly==0 && state->rx==0 && state->ry==255);
    assert(state->l2==190 && state->r2==210 && state->dpad==9);
    using namespace asb::dualsense::button;
    assert(state->buttons==(kCross|kL1|kR1|kL2|kR2|kPs));
    assert(state->gyroX==-32768 && state->gyroY==-1300 && state->gyroZ==600);
    assert(state->accelX==1024 && state->accelY==8192 && state->accelZ==1536);
    // Actual signed gyro samples from three labelled movements on firmware 7.2.2.8.
    auto checkGyro = [&](int g0, int g1, int g2, int pitch, int yaw, int roll) {
        put(17, g0); put(19, g1); put(21, g2); seal(ef);
        assert(v::unpack(ef, parsed));
        for (std::uint16_t firmware : {0x7226, 0x7228, 0x0000}) {
            auto controller = *id;
            controller.firmware = firmware;
            const auto sample = v::decodeInput(parsed, controller);
            assert(sample && sample->gyroX == pitch && sample->gyroY == yaw && sample->gyroZ == roll);
            assert(sample->accelX == 1024 && sample->accelY == 8192 && sample->accelZ == 1536);
        }
    };
    checkGyro(145, 2417, 150, 2417, -145, -150);       // pitch
    checkGyro(-3466, -258, -339, -258, 3466, 339);     // yaw
    checkGyro(449, -247, -1288, -247, -449, 1288);     // roll
    checkGyro(-32768, 32767, -32768, 32767, 32767, 32767);
    auto badEf=ef;badEf[8]^=1;assert(!v::unpack(badEf,parsed));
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
    auto reply=[](const v::Frame& frame){Bytes b{0};b.insert(b.end(),frame.begin(),frame.end());return b;};
    v::Frame off{};off[0]=0x5a;off[1]=0xa5;off[2]=0x10;off[3]=1;seal(off);
    auto on=off;on[6]=1;seal(on);
    auto owned=off;owned[10]='X';seal(owned);
    for(bool alreadyOn:{false,true}){
        fake.output.clear();fake.input={reply(f),reply(alreadyOn?on:off)};
        if(!alreadyOn){fake.input.push_back(reply(on));fake.input.push_back(reply(off));}
        v::RawInputRoute route(fake);v::Info verified{};
        assert(route.enable(verified,error));assert(route.changed()!=alreadyOn);
        assert(route.restore(error));
        if(alreadyOn)assert(fake.output.size()==2);
        else{
            assert(fake.output.size()==6);
            Bytes enable(33);enable[1]=0x5a;enable[2]=0xa5;enable[3]=0x11;enable[4]=7;
            enable[5]=enable[7]=enable[8]=enable[9]=0xff;enable[6]=1;enable[10]=0x15;
            assert(fake.output[2]==enable);
            enable[6]=0;enable[10]=0x14;assert(fake.output[4]==enable);
        }
    }
    fake.output.clear();fake.input={reply(f),reply(owned)};
    { v::RawInputRoute route(fake);v::Info verified{};assert(!route.enable(verified,error));assert(!route.changed()); }
    assert(fake.output.size()==2);
    auto* observer=new ReadOnlyDevice();observer->hid=h;
    asb::flydigi::Apex5Device device{asb::flydigi::TransportPtr(observer)};
    assert(!device.verifyIdentity(error) && !device.identity() && observer->output.empty());
    assert(!device.clearAll(error) && !device.setRumble(100,100,error) && observer->output.empty());
    auto chosen=asb::diagnostics::firstVerifiedCandidate(2,[&](std::size_t i){return i==0?device.verifyIdentity(error):true;},[]{return false;});
    assert(chosen && *chosen==1 && observer->output.empty());
}
