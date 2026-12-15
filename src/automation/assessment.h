#pragma once
#include "phone_trial.h"
#include "target_scene.h"
#include <turbojpeg.h>
#include <chrono>
#include <array>
#include <cmath>
#include <thread>
#include <atomic>
#include <functional>

namespace automation {
// WIC native centre crop -> TurboJPEG with selected chroma sampling once. Only the sequence changes.
// Independent of DWM, DXGI, presentation or display refresh.
class PressureSource {
    using Clock=std::chrono::steady_clock;
    SOCKET fd=INVALID_SOCKET;
    sockaddr_in dest{};
    std::vector<unsigned char> pixels;
    int side,payload,sampling;
    std::vector<std::vector<unsigned char>> packets;
    std::atomic<bool> halt{false},failed{false};
    std::thread worker;
    unsigned sequence=0;
    size_t encoded=0;
    static void put(unsigned char* p,unsigned n){auto v=htonl(n);std::memcpy(p,&v,4);}
public:
    std::atomic<int> sent{0},skipped{0};
    PressureSource(const IniStore& ini,int size,int port):pixels(benchmarkCrop(utf8ToWide(ini.get("Automation","target_image")),size)),
        side(size),payload(ini.get("Sender","dxjp_payload")=="1400"?1400:1200),
        sampling(ini.get("Sender","jpeg_detail","0")=="1"?TJSAMP_440:TJSAMP_420){
        dest.sin_family=AF_INET;dest.sin_port=htons(static_cast<u_short>(port));
        if(InetPtonA(AF_INET,ini.get("Automation","phone_host").c_str(),&dest.sin_addr)!=1)
            throw std::runtime_error("bad phone address");
        WSADATA w{};
        if(WSAStartup(MAKEWORD(2,2),&w))throw std::runtime_error("Winsock unavailable");
        fd=socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
        if(fd==INVALID_SOCKET){WSACleanup();throw std::runtime_error("UDP unavailable");}
        int timeout=100;
        setsockopt(fd,SOL_SOCKET,SO_SNDTIMEO,reinterpret_cast<const char*>(&timeout),sizeof(timeout));
    }
    ~PressureSource(){stop();closesocket(fd);WSACleanup();}
    void encode(int quality){
        stop();
        if(quality<70 || quality>100)throw std::runtime_error("invalid JPEG quality");
        struct Image{
            tjhandle handle=tjInitCompress();
            unsigned char* data=nullptr;
            ~Image(){if(data)tjFree(data);if(handle)tjDestroy(handle);}
        } jpeg;
        unsigned long bytes=0;
        if(!jpeg.handle || tjCompress2(jpeg.handle,pixels.data(),side,side*4,side,TJPF_BGRA,&jpeg.data,&bytes,
                sampling,quality,TJFLAG_FASTDCT)!=0 || !bytes || bytes>8388608)
            throw std::runtime_error("JPEG compression failed");
        encoded=bytes;
        unsigned parts=(bytes+payload-1)/payload;
        packets.resize(parts);
        for(unsigned i=0;i<parts;i++){
            unsigned at=i*payload,n=std::min<unsigned>(payload,bytes-at);
            auto& packet=packets[i];packet.assign(n+48,0);
            auto p=packet.data();std::memcpy(p,"DXJP",4);p[5]=1;p[7]=48;
            put(p+12,i);put(p+16,parts);put(p+20,bytes);put(p+24,at);put(p+28,n);
            std::memcpy(p+48,jpeg.data+at,n);
        }
    }
    unsigned nextSequence()const{return sequence+1;} // only while stopped
    int bytes()const{return static_cast<int>(encoded);}
    void stop(){halt=true;if(worker.joinable())worker.join();}
    bool error()const{return failed.load();}
    void start(int fps,int seconds){
        if(fps<1 || fps>240)throw std::runtime_error("test FPS outside 1-240");
        stop();sent=0;skipped=0;halt=false;failed=false;
        worker=std::thread([this,fps,seconds]{
            HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,2,TIMER_ALL_ACCESS);
            auto epoch=Clock::now();
            for(int i=0;i<fps*seconds && !halt;i++){
                auto target=epoch+std::chrono::nanoseconds(1000000000LL*i/fps);
                auto ns=std::chrono::duration_cast<std::chrono::nanoseconds>(target-Clock::now()).count();
                if(ns < -1000000000LL/fps){++skipped;continue;}
                if(timer && ns>300000){
                    LARGE_INTEGER due;due.QuadPart=-(ns-180000)/100;
                    if(SetWaitableTimer(timer,&due,0,nullptr,nullptr,FALSE))WaitForSingleObject(timer,50);
                }else if(!timer) std::this_thread::sleep_until(target);
                while(Clock::now()<target && !halt)YieldProcessor();
                if(halt)break;
                ++sequence;
                for(auto& packet:packets){
                    put(packet.data()+8,sequence);
                    int length=static_cast<int>(packet.size());
                    if(sendto(fd,reinterpret_cast<const char*>(packet.data()),length,0,
                          reinterpret_cast<sockaddr*>(&dest),sizeof(dest))!=length){failed=true;break;}
                }
                if(failed)break;
                ++sent;
            }
            if(timer)CloseHandle(timer);
        });
    }
};

struct PressureScore {
    int fps=0,quality=88;
    bool incremental=true,root=false,pass=false;
    double loss=1,latency=1e6;
};

inline int assessmentRefresh(const IniStore& ini){
    int refresh=std::stoi(ini.get("Automation","display_hz","0"));
    if(!refresh){
        DEVMODEW display{};display.dmSize=sizeof(display);
        if(!EnumDisplaySettingsW(nullptr,ENUM_CURRENT_SETTINGS,&display))
            throw std::runtime_error("desktop refresh unavailable");
        refresh=static_cast<int>(display.dmDisplayFrequency);
    }
    if(refresh<24 || refresh>1000)throw std::runtime_error("invalid display refresh");
    return refresh;
}

struct TrialCancelled : std::runtime_error {
    const char* source;
    explicit TrialCancelled(const char* reason):std::runtime_error("cancelled"),source(reason){}
};
inline void checkTrialStop(const std::atomic<bool>* cancel){
    if(cancel && cancel->load())throw TrialCancelled("requested");
    if(GetAsyncKeyState(VK_ESCAPE)&0x8000)throw TrialCancelled("escape");
}

template<class Record,class NoticeFn>
int assess(const IniStore& ini,PhoneTrial& trial,const json::Value& status,int side,Record record,
           NoticeFn notice,int& fps,const std::atomic<bool>* cancel,bool scheduler,const std::vector<int>& rates){
    using V=json::Value;
    auto arg=PhoneTrial::arg;
    auto require=[](bool ok,const char* error){if(!ok)throw std::runtime_error(error);};
    int refresh=assessmentRefresh(ini);
    int floorQuality=std::stoi(ini.get("Automation","quality_floor","70"));
    require(floorQuality>=70 && floorQuality<=88,"invalid quality floor");
    int seconds=std::clamp(std::stoi(ini.get("Automation","assessment_seconds","300")),180,3600);
    auto id=status.at("model").at("activeId").asString();
    bool allowRoot=trial.read("rootLowLatency").asBool() || ini.get("Automation","compare_root","0")=="1";
    PressureSource source(ini,side,static_cast<int>(trial.read("port").asInt()));
    V env=arg("refresh",refresh);env["seconds"]=seconds;env["rootTest"]=allowRoot;
    env["modelId"]=id;env["preview"]=status.at("previewVisible");env["blackout"]=status.at("blackout");
    env["qualityFloor"]=floorQuality;
    env["score"]=trial.read("score");env["iou"]=trial.read("iou");
    record("environment",env);
    auto pause=[&](int ms){
        auto end=GetTickCount64()+ms;
        do{
            checkTrialStop(cancel);
            require(!source.error(),"sender socket failure");
            Sleep(10);
        }while(GetTickCount64()<end);
    };
    auto sample=[&](const char* action){
        auto data=trial.call("device_assessment",arg("action",action));
        require(data.at("foreground").asBool() && !data.at("output").asBool(true),"foreground/output changed");
        require(data.at("thermal").asInt()<3,"thermal limit; cool down before retry");
        return data;
    };
    auto close=[&]{
        source.stop();
        if(trial.stream){trial.call("stream_stop");trial.stream=false;pause(250);}
    };
    auto open=[&](bool inc,bool root,int quality){
        close();trial.set("incrementalJpeg",inc);trial.set("rootLowLatency",root);
        source.encode(quality);
        trial.stream=true;
        trial.call("stream_start",arg("udpPolicy",ini.get("Automation","udp_policy","auto")));
        source.start(120,20);
        pause(650);trial.call("inference_start");
        for(int i=0;i<60;i++){
            pause(150);auto snap=trial.call("stream_snapshot");
            if(snap.at("frameDetectionAgeMs").asInt(999)<300 && snap.at("width").asInt()==side &&
                    snap.at("frameDetectionCount").asInt()>0)break;
            require(i!=59,"need a recognized full-size test image");
        }
        pause(1700);
        auto data=sample("sample");
        for(int i=0;root && i<32 && data.at("rootState").asString()=="STARTING";++i){
            pause(200);data=sample("sample");
        }
        record("warm",data);
        source.stop();pause(180);
        return !root || data.at("rootState").asString()=="ACTIVE";
    };
    auto run=[&](PressureScore setting,int rate,int duration,const char* phase){
        fps=rate;setting.fps=fps;
        notice(std::to_wstring(fps)+L" FPS · "+std::to_wstring(duration)+L" 秒 · JPEG "+std::to_wstring(setting.quality)
            +(setting.incremental?L" 增量开":L" 增量关")+(setting.root?L" ROOT":L""));
        source.start(fps,1);pause(1050);source.stop();pause(100);
        sample("reset");
        const int first=static_cast<int>(source.nextSequence());
        source.start(fps,duration);
        auto start=GetTickCount64();
        long long prev=0,lastDone=0;double worst=0;
        for(int t=0;t<duration;){
            t=std::min(duration,t+5);
            auto remaining=static_cast<long long>(start+1000LL*t)-static_cast<long long>(GetTickCount64());
            if(remaining>0)pause(static_cast<int>(remaining));
            if(t==duration){source.stop();pause(180);}
            int count=source.sent.load();
            auto data=sample("sample");auto done=data.at("completed").asInt();
            require(data.at("running").asBool(),"phone inference stopped");
            if(setting.root)require(data.at("rootState").asString()=="ACTIVE","ROOT lease lost");
            // Align the denominator to the phone snapshot, not the earlier Windows poll.
            // After draining, also charge the missing suffix and completely silent streams.
            auto aligned=t==duration?count:(done?data.at("lastSequence").asInt()-first+1:0);
            require(aligned>=prev && aligned>=done && (!done || data.at("firstSequence").asInt()>=first),"invalid frame sequence");
            data["alignedSent"]=aligned;
            double loss=aligned>prev?std::max(0.0,1.0-static_cast<double>(done-lastDone)/static_cast<double>(aligned-prev)):1;
            worst=std::max(worst,loss);
            data["sent"]=count;data["seconds"]=t;data["intervalLoss"]=loss;
            record("interval",data);
            prev=aligned;lastDone=done;
            if(t==duration || (duration>=180 && t>=15 && worst>.025)){
                source.stop();
                double total=static_cast<double>(rate)*t;
                // Sender pacing still gates the whole trial. Compare phone options only
                // against frames that actually left Windows, aligned to the snapshot.
                setting.loss=aligned?1-static_cast<double>(done)/static_cast<double>(aligned):1;
                data["downstreamLoss"]=setting.loss;
                setting.latency=data.at("p95UpperMs").asDouble(-1);
                setting.pass=t==duration && done<=count && count>=.995*total && done>=.995*total &&
                        worst<=.025 && setting.latency>0 && data.at("detected").asInt()>=.99*done;
                data["pass"]=setting.pass;data["quality"]=setting.quality;
                data["incremental"]=setting.incremental;data["root"]=setting.root;
                data["worstLoss"]=worst;data["completedFps"]=static_cast<double>(done)/t;
                data["skipped"]=source.skipped.load();data["jpegBytes"]=source.bytes();
                record(phase,data);break;
            }
        }
        return setting;
    };
    // Balanced JPEG comparison. ROOT is only probed if enabled locally or explicitly requested.
    auto better=[](const PressureScore& a,const PressureScore& b){
        if(a.pass!=b.pass)return a.pass;
        if(std::abs(a.loss-b.loss)>.003)return a.loss<b.loss;
        return a.latency>0 && (b.latency<=0 || a.latency+.1<b.latency);
    };
    int reference=std::clamp(refresh,30,240);
    if(ini.get("Automation","reference_fps")!="")reference=std::clamp(std::stoi(ini.get("Automation","reference_fps")),60,240);
    PressureScore base;
    auto compare=[&](bool inc,bool root){
        PressureScore s;s.incremental=inc;s.root=root;
        if(!open(inc,root,88)){record("root_unavailable",V::object());return s;}
        return run(s,reference,10,"option");
    };
    if(scheduler){
        require(allowRoot,"ROOT comparison not requested");
        const bool inc=trial.read("incrementalJpeg").asBool();
        auto targets=rates.empty()?std::vector<int>{reference}:rates;
        for(int rate:targets){
            fps=rate;
            require(open(inc,false,88),"baseline failed");
            require(sample("sample").at("rootState").asString()=="OFF","baseline not OFF");
            PressureScore plain;plain.incremental=inc;
            auto a=run(plain,rate,10,"option");
            require(open(inc,true,88),"ROOT unavailable");
            auto boosted=plain;boosted.root=true;
            auto b=run(boosted,rate,10,"option");
            auto c=run(boosted,rate,10,"option");
            require(open(inc,false,88),"baseline failed");
            require(sample("sample").at("rootState").asString()=="OFF","ROOT still active");
            auto d=run(plain,rate,10,"option");
            V summary=arg("allPassed",a.pass && b.pass && c.pass && d.pass);
            summary["rootRecommended"]=b.pass && c.pass && better(b,a) && better(c,d);
            summary["baselineP95Mean"]=(a.latency+d.latency)/2;
            summary["rootP95Mean"]=(b.latency+c.latency)/2;
            record("scheduler",summary);
        }
        close();require(trial.restore(),"restore failed");
        record("completed",V::object());return 0;
    }
    auto first=compare(true,false);
    auto second=compare(false,false);
    auto third=run(second,reference,10,"option");
    auto fourth=compare(true,false);
    base=(better(second,first) && better(third,fourth))?second:fourth;
    if(allowRoot){
        auto elevated=compare(base.incremental,true);
        if(elevated.pass){
            auto again=run(elevated,reference,10,"option");
            auto repeatPlain=compare(base.incremental,false);
            if(again.pass && better(elevated,base) && better(again,repeatPlain))base=elevated;
        }
    }
    require(open(base.incremental,base.root,88),"cannot restore selected scheduler");
    // Find the boundary, then refine it in 5 FPS steps. Never bind the search to refresh.
    int low=0,high=0;
    for(int rate:{60,120,180,240}){
        auto s=run(base,rate,6,"probe");
        if(!s.pass && !run(base,rate,8,"retry").pass){high=rate;break;}
        low=rate;
    }
    if(!high)high=245;
    while(high-low>5){
        int mid=((high+low)/10)*5;
        if(mid<15)break;
        if(run(base,mid,8,"probe").pass)low=mid;else high=mid;
    }
    const int target=std::min(refresh,240);
    if(low<target){
        int previousQuality=88;
        for(int q:{std::max(80,floorQuality),floorQuality}){
            if(q>=previousQuality)continue;
            previousQuality=q;
            source.encode(q);
            auto candidate=base;candidate.quality=q;
            int test=std::min(target,low+15);
            if(test<15 || !run(candidate,test,8,"quality").pass)continue;
            base=candidate;low=test;
            while(low+15<=target && run(base,low+15,6,"quality").pass)low+=15;
            if(low>=target)break;
        }
    }
    source.encode(base.quality);
    for(int attempt=0;attempt<5 && low>=15;attempt++){
        auto confirmed=run(base,low,seconds,"soak");
        if(confirmed.pass){
            close();require(trial.restore(),"restore failed");
            V result=arg("action","save");
            result["modelId"]=id;result["refresh"]=refresh;result["stable"]=low;
            result["seconds"]=seconds;result["quality"]=base.quality;
            result["incremental"]=base.incremental;result["root"]=base.root;
            result["recommended"]=std::min(refresh,low);
            trial.call("device_assessment",result);
            record("recommendation",result);
            notice(L"实测 "+std::to_wstring(low)+L" FPS · 推荐 "+std::to_wstring(std::min(refresh,low))+L" FPS · 详见手机性能页");
            record("completed",V::object());return 0;
        }
        low-=std::max(5,(low/100)*5);
    }
    throw std::runtime_error("no verified rate; check sender pacing, network and thermal state");
}
}
