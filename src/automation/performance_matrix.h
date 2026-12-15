#pragma once
#include "bench.h"
#include <algorithm>
#include <set>

namespace automation {
namespace matrix {
using V=json::Value;
struct Candidate {
    V row;
    bool stable=false;
    double delivered=0, delay=0;
    int rate=0;
    bool beats(const Candidate& b) const {
        if(stable!=b.stable) return stable;
        if(stable && rate!=b.rate) return rate>b.rate;
        if(!stable && delivered!=b.delivered) return delivered>b.delivered;
        return delay<b.delay;
    }
};
inline void uniqueAdd(std::vector<int>& a,int n){
    if(std::find(a.begin(),a.end(),n)==a.end()) a.push_back(n);
}
inline int run(IniStore ini, const V& args, std::vector<int> rates,
               const std::atomic<bool>& cancel, Notice notice, std::function<void(const V&)> publish){
    const auto folder=fs::path(exeDir())/L"logs"/(L"matrix-"+std::to_wstring(GetTickCount64()));
    fs::create_directories(folder);
    std::ofstream file(folder/L"results.jsonl"),report(folder/L"summary.md");
    if(!file || !report) throw std::runtime_error("cannot create matrix report");
    auto emit=[&](V v){file<<v.dump()<<std::endl;publish(v);};
    auto check=[](bool valid,const std::string& msg){if(!valid)throw std::runtime_error(msg);};
    McpClient phone;std::string error;
    bool connected=phone.connect(ini.get("Automation","phone_host"),std::stoi(ini.get("Automation","phone_port","8765")),
                                 ini.get("Automation","phone_token"),&error);
    check(connected,error);
    PhoneTrial t(phone);
    ini.set("Automation","matrix_poll","1");
    auto ready=[&](){
        auto s=t.call("app_status");
        check(s.at("foreground").asBool() && !s.at("mouse").at("output").asBool(true)
            && !s.at("stream").at("receiving").asBool(true) && !s.at("inference").at("running").asBool(true),
            "foreground, idle phone and disabled output required");
    };
    ready();
    auto lib=t.call("model_list");
    const auto original=lib.at("activeId").asString();
    check(!original.empty(),"select a model first");
    std::map<std::string,std::string> names;
    std::vector<std::string> ids;
    for(const auto& entry:lib.at("models").asArray()){
        auto id=entry.at("id").asString();
        names[id]=entry.at("name").asString();
        if(!args.contains("modelIds"))ids.push_back(id);
    }
    if(args.contains("modelIds")){
        check(args.at("modelIds").isArray(),"modelIds must be an array");
        for(auto& item:args.at("modelIds").asArray()){
            auto id=item.asString();
            check(names.count(id) && std::find(ids.begin(),ids.end(),id)==ids.end(),"unknown or duplicate model");
            ids.push_back(id);
        }
    }
    check(!ids.empty(),"no models");
    std::vector<int> qualities;
    if(args.contains("qualities")){
        check(args.at("qualities").isArray(),"qualities must be an array");
        for(auto& item:args.at("qualities").asArray()){
            double q=item.asDouble();
            check(item.isNumber() && q>=70 && q<=100 && std::floor(q)==q,"JPEG quality must be an integer 70..100");
            uniqueAdd(qualities,static_cast<int>(q));
        }
        check(!qualities.empty(),"no qualities");
    }else qualities={88,90,95,100};
    DEVMODEW display{};display.dmSize=sizeof(display);
    int hz=EnumDisplaySettingsW(nullptr,ENUM_CURRENT_SETTINGS,&display) && display.dmDisplayFrequency>=30 ?
        std::min(240,static_cast<int>(display.dmDisplayFrequency)):60;
    if(rates.empty()){
        for(int rate:{60,90,120,144,165,200,240}) if(rate<=hz) uniqueAdd(rates,rate);
        uniqueAdd(rates,hz);
    }else for(int rate:rates)check(rate<=hz,"rate exceeds actual display Hz");
    const bool jpegDetail=ini.get("Sender","jpeg_detail","0")=="1";
    auto start=PhoneTrial::arg("phase","matrix_start");
    start["jpegDetail"]=jpegDetail;
    start["folder"]=wideToUtf8(folder.wstring());start["displayHz"]=hz;
    start["total"]=static_cast<int>(ids.size()*rates.size()*qualities.size());emit(start);
    notice(L"批测结果 "+folder.wstring());
    report<<"# UDP performance matrix\n\nDisplay "<<hz<<" Hz. JPEG "<<(jpegDetail?"4:4:0":"4:2:0")<<". Performance only. Worst sampled phone P95, not PC-to-result.\n\n"
          <<"| Model | Side | JPEG | FPS | Mean FPS | Min FPS | Phone P95 ms | Observed drops | CPU % | Mbps | Stable |\n"
          <<"|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---|\n";
    auto select=[&](const std::string& id){
        if(t.call("model_list").at("activeId").asString()==id)return;
        t.call("model_select",PhoneTrial::arg("id",id));
        for(int i=0;i<100;i++){
            Sleep(100);
            if(t.call("model_list").at("activeId").asString()==id)return;
        }
        throw std::runtime_error("model switch timeout");
    };
    int index=0,failures=0;
    bool trialsRestored=true;
    int incomplete=0,finished=0;
    Candidate overall;
    std::vector<Candidate> winners;
    std::string fatal, cancelSource;
    try {
        for(const auto& id:ids){
            if(cancel)break;
            ready();
            Candidate best;
            try {
                auto info=t.call("model_inspect",PhoneTrial::arg("id",id));
                check(info.at("inputs").size()==1,"single input required");
                const auto& input=info.at("inputs")[0];
                const auto& shape=input.at("shape");
                check(shape.isArray() && shape.size()==4,"expected NHWC");
                int side=static_cast<int>(shape[1].asInt());
                check(shape.size()==4 && shape[0].asInt()==1 && side==shape[2].asInt() && side>=32 && side<=4096 &&
                    shape[3].asInt()==3 && input.at("type").asString()=="INT8","unsupported model input");
                select(id);
                for(int rate:rates)for(int quality:qualities){
                    if(cancel)throw std::runtime_error("cancelled");
                    ready();
                    check(t.call("model_list").at("activeId").asString()==id,"model changed during benchmark");
                    V row=PhoneTrial::arg("phase","matrix_progress");
                    row["index"]=++index;row["model"]=id;row["name"]=names[id];row["side"]=side;
                    row["sha256"]=info.at("sha256");row["parameters"]=info.at("parameters");
                    row["rate"]=rate;row["quality"]=quality;row["jpegDetail"]=jpegDetail;row["gpuFlush"]=ini.get("Sender","gpu_flush","0")=="1";
                    row["gpuBoost"]=ini.get("Sender","gpu_boost","0")=="1";
                    row["rootLowLatency"]=ini.get("Automation","bench_root","0")=="1";
                    emit(row);
                    notice(std::to_wstring(index)+L"/"+std::to_wstring(start.at("total").asInt())+
                           L"  "+utf8ToWide(names[id])+L"  JPEG "+std::to_wstring(quality)+L"  "+std::to_wstring(rate)+L" FPS");
                    ini.set("Automation","bench_quality",std::to_string(quality));
                    bool verified=false;
                    auto collect=[&](const V& e){
                        const auto phase=e.at("phase").asString();
                        if(phase=="root_observed")row["rootFloorKHz"]=e.at("rootFloorKHz");
                        if(phase=="start"){
                            check(e.at("model").asString()==info.at("sha256").asString(),"wrong active model");
                            row["folder"]=e.at("folder");
                        }else if(phase=="restore" || phase=="error"){
                            verified=e.at("restored").asBool();
                            if(phase=="error"){
                                for(auto key:{"error","afterPhase","elapsedMs","restoreMs","cancelSource"})
                                    if(e.contains(key))row[key]=e.at(key);
                                if(e.contains("cancelSource"))cancelSource=e.at("cancelSource").asString();
                            }
                        }else if(phase=="throughput"){
                            for(auto k:{"complete","invalidWindows","historyGaps","requiredWindows","min","mean","windows",
                                        "worstPhoneP95","observedDrops","cpuPercent","rxMbps","meterUnavailable",
                                        "sustainedFps","elapsedMs","maxHistoryRpcMs"})row[k]=e.at(k);
                        }
                    };
                    int code=benchmark(ini,"throughput",notice,&cancel,{rate},collect);
                    row["phase"]="matrix_row";
                    if(code>=2)row["complete"]=false;
                    row["restored"]=verified;
                    trialsRestored=trialsRestored && verified;
                    ++finished;
                    if(!row.at("complete").asBool())++incomplete;
                    auto drops=row.at("observedDrops").asInt();
                    auto worst=row.at("worstPhoneP95").asDouble();
                    row["stable"]=code==0 && row.at("min").asDouble()>=.95*rate && !drops && worst>0;
                    row["exitCode"]=code;emit(row);
                    report<<"| "<<names[id]<<" ("<<id<<")"<<" | "<<side<<" | "<<quality<<" | "<<rate<<" | "<<row.at("mean").asDouble()
                          <<" | "<<row.at("min").asDouble()<<" | "<<worst<<" | "<<drops<<" | "
                          <<row.at("cpuPercent").dump()<<" | "<<row.at("rxMbps").dump()<<" | "
                          <<(!row.at("complete").asBool()?"incomplete":row.at("stable").asBool()?"yes":"no")<<" |"<<std::endl;
                    check(verified,"trial restore unverified");
                    if(!cancelSource.empty())throw std::runtime_error("cancelled");
                    check(code<2,"benchmark failed; see trial timeline");
                    if(!row.at("complete").asBool() || worst<=0 || !row.at("stable").asBool())continue;
                    Candidate c{row,row.at("stable").asBool(),row.at("mean").asDouble(),worst,rate};
                    if(best.rate==0 || c.beats(best))best=c;
                }
            } catch(const std::exception& e){
                if(!trialsRestored || !cancelSource.empty())throw;
                if(cancel) break;
                best=Candidate{};
                report<<"| "<<id<<" | — | — | — | — | — | — | — | — | — | failed |"<<std::endl;
                notice(L"跳过 "+utf8ToWide(names[id])+L" "+utf8ToWide(e.what()));
                auto bad=PhoneTrial::arg("phase","matrix_error");bad["model"]=id;bad["error"]=e.what();emit(bad);
            }
            if(!best.rate && !cancel)++failures;
            if(best.rate && !cancel){
                best.row["phase"]="model_best";emit(best.row);winners.push_back(best);
                if(!overall.rate || best.beats(overall))overall=best;
            }
        }
    }catch(const std::exception& e){fatal=e.what();}
    bool restored=false;
    try{ready();select(original);restored=trialsRestored;}catch(const std::exception& e){fatal=e.what();}
    report<<"\n## Fastest measured settings by model\n";
    for(const auto& c:winners)report<<"\n- "<<c.row.dump()<<"\n";
    auto last=PhoneTrial::arg("phase","matrix_end");
    last["restored"]=restored;last["cancelled"]=bool(cancel) || !cancelSource.empty();
    if(!cancelSource.empty())last["cancelSource"]=cancelSource;
    last["failedModels"]=failures;
    last["folder"]=start.at("folder");last["error"]=fatal;
    last["finishedRows"]=finished;
    last["incompleteRows"]=incomplete;
    last["trialsRestored"]=trialsRestored;
    const bool complete=!cancel && fatal.empty() && !incomplete && finished==start.at("total").asInt();
    last["complete"]=complete;
    if(overall.rate && complete && restored && !failures){
        last["fastest"]=overall.row;
        report<<"\n## Fastest across models\n\n"<<overall.row.dump()<<"\n";
        notice(L"性能最快 "+utf8ToWide(overall.row.at("name").asString())+L"  JPEG "+
            std::to_wstring(overall.row.at("quality").asInt())+L"  "+std::to_wstring(overall.rate)+
            (overall.stable?L" FPS":L" FPS（未达稳定线）"));
    }
    report<<"\n## Final status\n\n"<<last.dump()<<std::endl;
    emit(last);notice(L"批测报告 "+(folder/L"summary.md").wstring());
    return last.contains("fastest") ? 0:2;
}
}
}
