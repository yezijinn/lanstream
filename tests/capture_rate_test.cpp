// MSVC /W4 /WX /O2 /MT /std:c++17 /utf-8. --replay accepts
// group,fps,arrivals,sent,spanMs in chronological order for each stream.
#include "../src/common/capture_counters.h"
#include <cassert>
#include <iostream>
#include <sstream>
#include <string>
#include <limits>
#include <algorithm>
#ifdef NDEBUG
#error Assertions required
#endif
using namespace ether_stream;

int main(int argc, char** argv) {
    CaptureRateMonitor m;
    using R=CaptureRate;
    assert(!m.observe(240,400,400,3600.).spanMs);
    assert(!m.observe(240,400,400,std::numeric_limits<double>::quiet_NaN()).spanMs);
    assert(!m.observe(0,400,400,2000.).spanMs);
    assert(!m.observe(240,0,0,2000.).spanMs);
    assert(m.observe(240,380,380,2000.).state==R::Observing);
    const auto r=m.observe(240,384,384,2000.);
    assert(r.state==R::InputLimited && r.inputTenths==1910 && r.spanMs==4000 && r.tryFps==165);
    assert(m.observe(240,480,480,2000.).state==R::Observing);
    assert(m.observe(240,480,380,2000.).state==R::Observing);
    assert(m.observe(240,480,380,2000.).state==R::OutputLimited);
    assert(m.observe(165,470,330,2000.).state==R::Observing);
    assert(m.observe(165,480,330,2000.).state==R::Observing);
    assert(m.observe(240,455,455,2000.).state==R::Observing);
    assert(m.observe(240,457,457,2000.).state==R::InputLimited); // exactly 95%
    assert(m.observe(200,390,390,2000.).state==R::Observing);
    assert(m.observe(200,390,390,2000.).state==R::Observing); // exactly 97.5%
    assert(m.observe(200,386,386,2000.).state==R::InputLimited);
    assert(m.observe(200,400,400,2000.).state==R::Observing);
    assert(m.observe(200,398,358,2000.).state==R::Observing);
    assert(m.observe(200,400,370,2000.).state==R::OutputLimited);
    assert(m.observe(240,0,0,2000.).spanMs==0);
    assert(m.observe(240,380,380,2000.).state==R::Observing);
    CaptureCounters c;
    const std::wstring head=L"[统计] FPS=191.0";
    const std::wstring tail=L" 跳过=0 丢帧=0 纯指针=7 桌面合并=0 排队覆盖=0 防合并等待=0 预测等待=0 预测直取=0";
    assert(c.update(head+L" 采集统计=1910,4000,1,165"+tail));
    assert(c.rate.state==R::InputLimited && c.rate.tryFps==165 && c.rate.spanMs==4000 && c.rate.inputTenths==1910);
    for(auto bad:{L"0",L"0,4000,3,0",L"0,4000,2,165",L"0,2000,1,165",L"0,4000,1,-1",L"0,4000,1,164a"})
        assert(!c.update(head+L" 采集统计="+bad+tail) && c.rate.tryFps==165);
    assert(c.update(head+tail) && !c.rate.spanMs && !c.rate.tryFps && c.pointerOnly==7);
    assert(!c.complete);
    const std::wstring stop=L"[停发统计] 跳过=8 丢帧=3 纯指针=19 桌面合并=2 排队覆盖=3 防合并等待=0 预测等待=0 预测直取=0 停发取消=1";
    assert(c.update(stop) && c.complete && c.replaced==3 && c.dropped==3 && c.skipped==8 && c.cancelledOnStop==1);
    assert(!c.update(stop.substr(0,stop.size()-1)) && c.complete && c.replaced==3);
    assert(!c.update(L"x"+stop));
    assert(!c.update(L"[停发统计] 跳过=8 丢帧=0"+stop.substr(stop.find(L" 纯指针="))));
    assert(c.update(head+tail) && !c.complete && c.replaced==0 && !c.cancelledOnStop);
    if(argc==1) { std::cout<<"capture rate checks passed\n"; return 0; }
    if(argc!=2 || std::string(argv[1])!="--replay") return 2;
    std::string line,prior;
    CaptureRateMonitor replay;
    while(std::getline(std::cin,line)){
        std::replace(line.begin(),line.end(),',',' ');
        std::istringstream in(line);
        std::string group;
        unsigned target;
        uint64_t arrivals,sent;
        double ms;
        if(!(in>>group>>target>>arrivals>>sent>>ms)) return 3;
        if(group!=prior) { replay={}; prior=group; }
        const auto rate=replay.observe(target,arrivals,sent,ms);
        std::cout<<group<<','<<rate.name()<<','<<rate.inputTenths<<','<<rate.spanMs<<','<<rate.tryFps<<'\n';
    }
}