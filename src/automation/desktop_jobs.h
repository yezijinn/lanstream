#pragma once
#include "ndi_io_sample.h"
#include "performance_matrix.h"
#include "../sender/high_refresh_profile.h"
#include "automation.h"

namespace automation {
// The listener serializes requests. Workers publish snapshots without holding
// this lock across phone RPC, sender shutdown or cancellation.
class DesktopJobs {
    using V=json::Value;
    std::atomic<bool> testing{false}, cancel{false}, sending{false};
    std::thread worker;
    std::mutex mutex,launch;
    V result=V::object();
    EngineProcess sender;
    std::wstring config;
    Automation& app;
    static V fail(const std::string& s){
        V v=PhoneTrial::arg("ok",false);v["error"]=s;return v;
    }
    static int integer(const V& args,const char* key,int def,int lo,int hi){
        if(!args.contains(key))return def;
        auto& v=args.at(key);
        double d=v.asDouble();
        if(!v.isNumber() || !(d>=lo && d<=hi) || std::floor(d)!=d)
            throw std::runtime_error(std::string("invalid ")+key);
        return static_cast<int>(d);
    }
    IniStore settings(){
        IniStore ini;AppError error;
        if(!ini.load(config,error))throw std::runtime_error("save local configuration first");
        return ini;
    }
    std::atomic<bool> sendingRestart{false};
    std::atomic<int> sendingPayload{1200};
    std::atomic<bool> sendingNdi{false}, sendingDetail{false};
    std::atomic<int> sendingTexture{0}, sendingCaptureMode{0}, sendingWindow{0}, sendingPid{0};
    std::atomic<bool> sendingPair{false}, sendingFilter{false}, sendingPoll{false}, sendingAdaptiveReadback{false}, sendingPrefetch{false}, sendingCopyQueue{false}, sendingOverlap{false}, sendingMapped{false}, sendingCropPool{false}, sendingGpuEvent{false}, sendingFence{false}, sendingEarlyRelease{false}, sendingInlineSubmit{false}, sendingSpareCore{false}, sendingPerfCores{false}, sendingGpuYield{false}, sendingFineTimer{false}, sendingBatch{false}, sendingCadence{false}, sendingAutoWake{false}, sendingWorkerWake{false};
    std::atomic<bool> sendingCaptureWake{false}, sendingWake{false}, sendingBoost{false}, sendingFlush{false};
    std::atomic<bool> sendingMergeGuard{false}, sendingPointerPredict{false};
    V senderStatus(bool closing=false){
        bool live=sender.running();
        sending=live;
        V v=PhoneTrial::arg("running",live);
        v["pointer"]=PointerSettings::read().describe();
        v["flipAwareRequested"]=GetEnvironmentVariableW(L"LANSTREAM_FLIP_AWARE",nullptr,0)!=0;
        v["jpegHandoffRequested"]=GetEnvironmentVariableW(L"LANSTREAM_JPEG_HANDOFF",nullptr,0)!=0;
        v["captureGuardRequested"]=GetEnvironmentVariableW(L"LANSTREAM_CAPTURE_GUARD",nullptr,0)!=0;
        v["autoRefreshCoreRequested"]=GetEnvironmentVariableW(L"LANSTREAM_AUTO_REFRESH_CORE",nullptr,0)!=0;
        v["jpegSingleThreadRequested"]=GetEnvironmentVariableW(L"LANSTREAM_SERIAL_JPEG",nullptr,0)!=0;
        if(live && !sendingNdi){
            v["dxjpCopyOverlap"]=sendingOverlap.load();
            v["dxjpMappedReadback"]=sendingMapped.load();
            v["wgcCropPool"]=sendingCropPool.load();
            v["dxjpGpuEvent"]=sendingGpuEvent.load();
            v["dxgiFence"]=sendingFence.load();
            v["dxgiEarlyRelease"]=sendingEarlyRelease.load();
            v["dxgiInlineSubmit"]=sendingInlineSubmit.load();
            v["dxgiSpareCore"]=sendingSpareCore.load();
            v["dxgiPerfCores"]=sendingPerfCores.load();
            v["dxgiGpuYield"]=sendingGpuYield.load();
            v["dxjpBatch"]=sendingBatch.load();
            v["dxgiFineTimer"]=sendingFineTimer.load();
            v["dxjpCadence"]=sendingCadence.load();
            v["dxgiMergeGuard"]=sendingMergeGuard.load();
            v["dxgiPointerPredict"]=sendingPointerPredict.load();
            v["jpegDetail"]=sendingDetail.load();v["dxjpPayload"]=sendingPayload.load();v["jpegRestart"]=sendingRestart.load();}
        if(live){
            // These are launch requests. The child logs the OS priority result.
            if(sendingNdi)v["ndiFilter"]=sendingFilter.load();
            if(sendingNdi){
                v["ndiReadbackPoll"]=sendingPoll.load();
                v["ndiTexture"]=sendingTexture.load();
                v["ndiPair"]=sendingPair.load();
                v["ndiWorkerWake"]=sendingWorkerWake.load();
                v["ndiAutoWake"]=sendingAutoWake.load();
                v["ndiCadence"]=sendingCadence.load();
                v["ndiCopyOverlap"]=sendingOverlap.load();
                v["ndiCopyQueue"]=sendingCopyQueue.load();
                v["ndiReadbackPrefetch"]=sendingPrefetch.load();
                v["ndiAdaptiveReadback"]=sendingAdaptiveReadback.load();
            }
            if(sendingNdi)v["ndiCaptureWake"]=sendingCaptureWake.load();
            v["captureMode"]=sendingCaptureMode.load();
            if(sendingCaptureMode==3 || sendingCaptureMode==4){
                v["captureWindow"]=sendingWindow.load();
                v["capturePid"]=sendingPid.load();
            }
            v["fastWake"]=sendingWake.load();
            v["gpuBoost"]=sendingBoost.load();
            v["gpuFlush"]=sendingFlush.load();
        }
        if(live){v["protocol"]=sendingNdi?"ndi":"udp";sender.refreshLog();v["fps"]=sender.fps();v["pid"]=static_cast<int>(sender.pid());}
        if (closing && !live) sender.refreshLog();
        if(sender.captureCounters().valid && (live || (closing && sender.captureCounters().complete))){
            const auto& counts=sender.captureCounters();
            V stats=V::object();
            stats["dxgiPointerOnly"]=static_cast<double>(counts.pointerOnly);
            stats["dxgiMerged"]=static_cast<double>(counts.merged);
            stats["throttled"]=static_cast<double>(counts.skipped);
            stats["dropped"]=static_cast<double>(counts.dropped);
            if(counts.complete) stats["cancelledOnStop"]=static_cast<double>(counts.cancelledOnStop);
            stats["queueReplaced"]=static_cast<double>(counts.replaced);
            stats["mergeWaits"]=static_cast<double>(counts.mergeWaits);
            stats["predictionWaits"]=static_cast<double>(counts.predictionWaits);
            stats["predictionBypasses"]=static_cast<double>(counts.predictionBypasses);
            v["captureCounters"]=stats;
            v["captureCountersFinal"]=counts.complete;
            if(counts.rate.spanMs) {
                V sample=V::object();
                sample["beforeThrottleFps"]=counts.rate.inputTenths/10.;
                sample["spanMs"]=static_cast<int>(counts.rate.spanMs);
                sample["state"]=counts.rate.name();
                if(counts.rate.tryFps) sample["tryFps"]=static_cast<int>(counts.rate.tryFps);
                v["captureRate"]=sample;
            }
        }
        v["log"]=wideToUtf8(sender.logPath());
        return v;
    }
    V tuneNdiIo(){
        std::lock_guard<std::mutex> guard(launch);
        if(!sendingNdi || !sender.running())return fail("Start the MCP NDI sender and receiver first");
        const DWORD pid=sender.pid();
        DWORD tid=0,percent=0;
        const DWORD err=NdiIoSample(pid).select(tid,percent);
        if(err)return fail("No priority change. Check live NDI traffic and Windows trace access. Code "+std::to_string(err));
        if(!sender.running()||sender.pid()!=pid)return fail("NDI sender stopped");
        HANDLE thread=OpenThread(THREAD_QUERY_INFORMATION|THREAD_SET_INFORMATION,FALSE,tid);
        if(!thread)return fail("Cannot open sender thread");
        const int before=GetThreadPriority(thread);
        const bool eligible=GetProcessIdOfThread(thread)==pid &&
            (before==THREAD_PRIORITY_NORMAL||before==THREAD_PRIORITY_ABOVE_NORMAL);
        const bool ok=eligible && (before==THREAD_PRIORITY_ABOVE_NORMAL ||
            SetThreadPriority(thread,THREAD_PRIORITY_ABOVE_NORMAL)) &&
            GetThreadPriority(thread)==THREAD_PRIORITY_ABOVE_NORMAL;
        CloseHandle(thread);
        if(!ok)return fail("No verified priority change for NDI sender");
        V v=PhoneTrial::arg("ok",true);
        v["pid"]=int(pid);v["tid"]=int(tid);v["eventSharePct"]=int(percent);
        v["changed"]=before==THREAD_PRIORITY_NORMAL;
        return v;
    }
    V startSender(const V& args){
        std::lock_guard<std::mutex> guard(launch);
        if(sending) senderStatus();
        if(active())return fail("job active");
        auto ini=settings();
        auto protocol=args.contains("protocol")?args.at("protocol").asString():"udp";
        if(protocol!="udp" && protocol!="ndi")return fail("bad protocol");
        if(args.contains("jpegRestart")){
            if(protocol!="udp" || !args.at("jpegRestart").isBool())return fail("jpegRestart requires UDP and boolean");
            ini.set("Sender","jpeg_restart",args.at("jpegRestart").asBool()?"1":"0");
        }
        if(args.contains("dxjpPayload")){
            const auto& size=args.at("dxjpPayload");
            if(protocol!="udp" || !size.isNumber() || (size.asDouble()!=1200 && size.asDouble()!=1400))
                return fail("dxjpPayload requires UDP and 1200 or 1400");
            ini.set("Sender","dxjp_payload",size.asDouble()==1400?"1400":"1200");
        }
        bool ndi=protocol=="ndi";
        const int captureMode=integer(args,"captureMode",
            ndi && GetEnvironmentVariableW(L"LANSTREAM_WGC",nullptr,0) ? 1 : 0,0,4);
        if(captureMode==2)return fail("invalid captureMode");
        if(args.contains("wgcCropPool") && !args.at("wgcCropPool").isBool())
            return fail("wgcCropPool requires a boolean");
        const bool cropPool=args.at("wgcCropPool").asBool(false);
        if(cropPool && captureMode!=1 && captureMode!=3)return fail("wgcCropPool requires captureMode=1 or 3");
        const int win=integer(args,"captureWindow",0,1,INT_MAX);
        const int owner=integer(args,"capturePid",0,1,INT_MAX);
        if(captureMode==3 || captureMode==4){
            DWORD pid=0;
            HWND target=static_cast<HWND>(LongToHandle(win));
            if(!win || !owner || !GetWindowThreadProcessId(target,&pid) || pid!=DWORD(owner) ||
               !IsWindowVisible(target) || IsIconic(target) || GetAncestor(target,GA_ROOT)!=target)
                return fail("captureMode 3/4 requires captureWindow and matching capturePid for a visible top-level window");
        }else if(win || owner)return fail("captureWindow and capturePid require captureMode 3/4");
        if(args.contains("dxjpCopyOverlap") && (ndi || !args.at("dxjpCopyOverlap").isBool()))
            return fail("dxjpCopyOverlap requires UDP and a boolean");
        if(args.contains("dxjpGpuEvent") && (ndi || !args.at("dxjpGpuEvent").isBool()))
            return fail("dxjpGpuEvent requires UDP and a boolean");
        if(args.contains("dxjpCadence") && (ndi || !args.at("dxjpCadence").isBool()))
            return fail("dxjpCadence requires UDP and a boolean");
        const bool dxjpCopy=args.at("dxjpCopyOverlap").asBool(false);
        if(args.contains("dxjpMappedReadback") && (ndi || !args.at("dxjpMappedReadback").isBool()))
            return fail("dxjpMappedReadback requires UDP and a boolean");
        bool dxjpMapped=args.at("dxjpMappedReadback").asBool(false);
        if(dxjpMapped && (captureMode!=0 || dxjpCopy))
            return fail("dxjpMappedReadback requires captureMode=0 and dxjpCopyOverlap=false");
        const bool dxjpCadence=args.at("dxjpCadence").asBool(false);
        if(args.contains("dxgiMergeGuard") && (ndi || !args.at("dxgiMergeGuard").isBool()))
            return fail("dxgiMergeGuard requires UDP and a boolean");
        const bool mergeGuard=args.at("dxgiMergeGuard").asBool(false);
        if(mergeGuard && (captureMode!=0 || !dxjpCadence))
            return fail("dxgiMergeGuard requires captureMode=0 and dxjpCadence=true");
        if(args.contains("dxgiPointerPredict") && (ndi || !args.at("dxgiPointerPredict").isBool()))
            return fail("dxgiPointerPredict requires UDP and a boolean");
        const bool predict=args.at("dxgiPointerPredict").asBool(false);
        if(predict && (mergeGuard || captureMode!=0 || !dxjpCadence))
            return fail("dxgiPointerPredict requires captureMode=0, dxjpCadence=true and dxgiMergeGuard=false");
        if(args.contains("jpegDetail") && (!args.at("jpegDetail").isBool() || ndi))
            return fail("jpegDetail requires UDP and a boolean value");
        bool detail=!ndi && args.at("jpegDetail").asBool(ini.get("Sender","jpeg_detail","0")=="1");
        auto host=ini.get("Automation","phone_host",ini.get("Sender","target_ip"));
        IN_ADDR ip{};
        if(!ndi && InetPtonA(AF_INET,host.c_str(),&ip)!=1)return fail("configure phone IPv4 locally");
        const bool gpuEvent=args.at("dxjpGpuEvent").asBool(false);
        if(gpuEvent && (dxjpCopy || captureMode==4 || (args.contains("gpuFlush") && !args.at("gpuFlush").asBool(false))))
            return fail("dxjpGpuEvent requires GPU flush, captureMode 0/1/3 and dxjpCopyOverlap=false");
        int fps=args.contains("fps")?integer(args,"fps",0,1,240):std::min(240,assessmentRefresh(ini));
        if(args.contains("gpuFlush") && !args.at("gpuFlush").isBool()) return fail("gpuFlush must be boolean");
        if(args.contains("gpuBoost") && !args.at("gpuBoost").isBool())return fail("gpuBoost must be boolean");
        if(args.contains("fastWake") && !args.at("fastWake").isBool())return fail("fastWake must be boolean");
        if(args.contains("ndiAutoWake") && (!ndi || !args.at("ndiAutoWake").isBool()))
            return fail("ndiAutoWake requires NDI and a boolean");
        const bool autoWake=ndi && args.at("ndiAutoWake").asBool(true);
        if(args.contains("ndiWorkerWake") && (!ndi || !args.at("ndiWorkerWake").isBool()))
            return fail("ndiWorkerWake requires NDI and a boolean");
        const bool workerWake=ndi && args.at("ndiWorkerWake").asBool(autoWake && fps>0 && fps<=200);
        const bool wake=args.at("fastWake").asBool((autoWake && !args.at("ndiCaptureWake").asBool(false)) || GetEnvironmentVariableW(L"ETHER_FAST_WAKE",nullptr,0)!=0);
        bool boost=args.at("gpuBoost").asBool(ini.get("Sender","gpu_boost","0")=="1");
        const bool fence=args.at("dxgiFence").asBool(false);
        const bool earlyRelease=args.at("dxgiEarlyRelease").asBool(false);
        for(const char* key : {"dxgiFence","dxgiEarlyRelease"}) {
            if(args.contains(key) && (ndi || !args.at(key).isBool() ||
               (args.at(key).asBool(false) && (captureMode!=0 || !gpuEvent || dxjpMapped))))
                return fail(std::string(key)+" requires UDP boolean, when enabled use captureMode=0, dxjpGpuEvent=true and dxjpMappedReadback=false");
        }
        if(args.contains("dxjpBatch") && (ndi || !args.at("dxjpBatch").isBool()))
            return fail("dxjpBatch requires UDP and a boolean");
        const bool batch=args.at("dxjpBatch").asBool(false);
        const bool fineTimer=args.at("dxgiFineTimer").asBool(false);
        if(args.contains("dxgiFineTimer") && (ndi || !args.at("dxgiFineTimer").isBool() ||
                (fineTimer && (captureMode!=0 || !gpuEvent || !dxjpCadence || dxjpCopy))))
            return fail("dxgiFineTimer requires UDP boolean, mode 0, dxjpGpuEvent=true, dxjpCadence=true and no COPY");
        const bool perfCores=args.at("dxgiPerfCores").asBool(false);
        const bool inlineSubmit=args.at("dxgiInlineSubmit").asBool(false);
        if(args.contains("dxgiInlineSubmit") && (ndi || !args.at("dxgiInlineSubmit").isBool() ||
                (inlineSubmit && !fineTimer)))
            return fail("dxgiInlineSubmit requires UDP boolean and dxgiFineTimer=true when enabled");
        const bool spareCore=args.at("dxgiSpareCore").asBool(false);
        if(args.contains("dxgiSpareCore") && (ndi || !args.at("dxgiSpareCore").isBool() ||
                (spareCore && (!fineTimer || fps!=240 || wake || perfCores))))
            return fail("dxgiSpareCore requires UDP boolean, when enabled use dxgiFineTimer=true, fps=240, fastWake=false and dxgiPerfCores=false");
        bool gpuYield=args.at("dxgiGpuYield").asBool(false);
        if(args.contains("dxgiPerfCores") && (ndi || !args.at("dxgiPerfCores").isBool() ||
                (perfCores && (captureMode!=0 || dxjpCopy || wake))))
            return fail("dxgiPerfCores requires UDP, a boolean and when enabled captureMode 0, fastWake=false and dxjpCopyOverlap=false");
        if(args.contains("dxgiGpuYield") && (ndi || !args.at("dxgiGpuYield").isBool() ||
                (gpuYield && (captureMode!=0 || dxjpCopy || boost || GetEnvironmentVariableW(L"ETHER_GPU_PRIORITY",nullptr,0)))))
            return fail("dxgiGpuYield requires UDP, a boolean and when enabled captureMode 0, GPU boost off and dxjpCopyOverlap=false");
        int port=integer(args,"port",std::stoi(ini.get("Sender","port","12345")),1,65535);
        if(port<1 || port>65535)return fail("invalid saved port");
        bool flush=args.at("gpuFlush").asBool(ini.get("Sender","gpu_flush","0")=="1");
        if(args.contains("ndiReadbackPoll") && (!ndi || !args.at("ndiReadbackPoll").isBool()))
            return fail("ndiReadbackPoll requires NDI and a boolean");
        if(args.contains("ndiFilter") && (!ndi || !args.at("ndiFilter").isBool()))
            return fail("ndiFilter requires NDI and a boolean");
        const bool filter=args.at("ndiFilter").asBool(false);
        if(args.contains("ndiPair") && (!ndi || !args.at("ndiPair").isBool()))
            return fail("ndiPair requires NDI and a boolean");
        if(args.contains("ndiCaptureWake") && (!ndi || !args.at("ndiCaptureWake").isBool()))
            return fail("ndiCaptureWake requires NDI and a boolean");
        const bool captureWake=args.at("ndiCaptureWake").asBool(false);
        if(captureWake && wake)return fail("ndiCaptureWake requires fastWake=false");
        const bool pairFilter=args.at("ndiPair").asBool(false);
        if(pairFilter && filter)return fail("select either ndiFilter or ndiPair");
        const bool poll=args.at("ndiReadbackPoll").asBool(false);
        if(args.contains("ndiAdaptiveReadback") && (!ndi || !args.at("ndiAdaptiveReadback").isBool()))
            return fail("ndiAdaptiveReadback requires NDI and a boolean");
        if(args.contains("ndiReadbackPrefetch") && (!ndi || !args.at("ndiReadbackPrefetch").isBool()))
            return fail("ndiReadbackPrefetch requires NDI and a boolean");
        if(args.contains("ndiCopyQueue") && (!ndi || !args.at("ndiCopyQueue").isBool()))
            return fail("ndiCopyQueue requires NDI and a boolean");
        const bool copyQueue=ndi && (captureMode==4 || args.at("ndiCopyQueue").asBool(false));
        if(args.contains("ndiCopyOverlap") && (!ndi || !args.at("ndiCopyOverlap").isBool()))
            return fail("ndiCopyOverlap requires NDI and a boolean");
        if(args.contains("ndiCadence") && (!ndi || !args.at("ndiCadence").isBool()))
            return fail("ndiCadence requires NDI and a boolean");
        const bool cadence=args.at("ndiCadence").asBool(false);
        const bool overlap=args.at("ndiCopyOverlap").asBool(false);
        if(overlap && !copyQueue)return fail("ndiCopyOverlap requires ndiCopyQueue=true");
        const bool prefetch=args.at("ndiReadbackPrefetch").asBool(false);
        const bool adaptiveReadback=args.at("ndiAdaptiveReadback").asBool(false);
        if(adaptiveReadback && !poll)return fail("ndiAdaptiveReadback requires ndiReadbackPoll=true");
        if(poll && args.contains("gpuFlush") && !flush)return fail("ndiReadbackPoll requires gpuFlush enabled or omitted");
        if(poll || gpuEvent)flush=true;
        int quality=integer(args,"quality",88,70,100);
        int crop=integer(args,"crop",0,32,4096);
        if(!crop || (!ndi && !args.contains("port"))){
            McpClient phone;std::string error;
            if(!phone.connect(host,std::stoi(ini.get("Automation","phone_port","8765")),
                              ini.get("Automation","phone_token"),&error))return fail("phone MCP unavailable; specify crop and port");
            PhoneTrial trial(phone);
            if(!args.contains("port"))port=static_cast<int>(trial.read("port").asInt());
            if(port<1 || port>65535)return fail("invalid phone port");
            auto current=trial.call("app_status");
            auto model=trial.call("model_inspect",PhoneTrial::arg("id",current.at("model").at("activeId")));
            const auto& input=model.at("inputs")[0];
            const auto& shape=input.at("shape");
            if(shape.size()!=4 || shape[0].asInt()!=1 || shape[3].asInt()!=3 ||
               shape[1].asInt()!=shape[2].asInt() || shape[1].asInt()<32 || shape[1].asInt()>4096 ||
               input.at("type").asString()!="INT8")return fail("square NHWC INT8 model required");
            if(crop && crop!=shape[1].asInt())return fail("crop differs from phone model");
            crop=static_cast<int>(shape[1].asInt());
        }
        if(args.contains("ndiTexture") && !ndi)return fail("ndiTexture requires NDI");
        const int texture=integer(args,"ndiTexture",0,0,2);
        if(texture && (filter || pairFilter || crop>576 || crop%16 ||
                       !IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE)))
            return fail("ndiTexture requires AVX2, crop multiple of 16 up to 576 and no ndiFilter/ndiPair");
        if(args.contains("traceInput") && !args.at("traceInput").isBool())return fail("traceInput must be boolean");
        const bool traceInput=args.at("traceInput").asBool(false);
        auto path=fs::path(exeDir())/L"logs"/L"mcp-sender.ini";
        fs::create_directories(path.parent_path());
        std::ofstream out(path);
        out<<"[Sender]\njpeg_detail="<<int(detail)<<"\ngpu_boost="<<int(boost)<<"\ngpu_flush="<<int(flush)<<"\nndi="<<(ndi?1:0)<<"\nprotocol=udp\nudp_dxjp=1\nudp_raw=0\ndxjp_payload="
            <<(ini.get("Sender","dxjp_payload")=="1400"?1400:1200)
            <<"\ntarget_ip="<<host<<"\nport="<<port<<"\ncrop="<<crop<<"\nquality="<<quality<<"\nfps="<<fps<<"\n";
        const bool restart=!ndi && ini.get("Sender","jpeg_restart","0")=="1";
        // Resolve once and always pass explicit flags, including false, so
        // pc_sender_status and the child engine agree on the readback path.
        if (fineTimer && ::ether_stream::preferMappedYield(
                fineTimer, crop, fps, quality, restart, detail,
                fence || earlyRelease || perfCores || mergeGuard || predict || spareCore || inlineSubmit ||
                batch || boost || wake || GetEnvironmentVariableW(L"ETHER_GPU_PRIORITY",nullptr,0) ||
                args.contains("dxjpMappedReadback") || args.contains("dxgiGpuYield"))) {
            dxjpMapped = true;
            gpuYield = true;
        }
        out<<"capture_mode="<<captureMode<<"\n";
        if(captureMode==3 || captureMode==4)out<<"capture_window="<<win<<"\ncapture_pid="<<owner<<"\n";
        if(cropPool)out<<"wgc_crop_pool=1\n";
        if(fence)out<<"dxgi_fence=1\n";
        if(earlyRelease)out<<"dxgi_early_release=1\n";
        if(inlineSubmit)out<<"dxgi_inline_submit=1\n";
        if(spareCore)out<<"dxgi_spare_core=1\n";
        if(perfCores)out<<"dxgi_perf_cores=1\n";
        if(batch)out<<"dxjp_batch=1\n";
        if(fineTimer)out<<"dxgi_fine_timer=1\n";
        out<<"dxgi_gpu_yield="<<int(gpuYield)<<"\n";
        if(gpuEvent)out<<"dxjp_gpu_event=1\n";
        out<<"dxjp_mapped_readback="<<int(dxjpMapped)<<"\n";
        if(dxjpCopy)out<<"dxjp_copy_overlap=1\n";
        if(dxjpCadence)out<<"dxjp_cadence=1\n";
        if(mergeGuard)out<<"dxgi_merge_guard=1\n";
        if(predict)out<<"dxgi_pointer_predict=1\n";
        if(captureWake)out<<"ndi_capture_wake=1\n";
        if(texture)out<<"ndi_texture="<<texture<<"\n";
        if(pairFilter)out<<"ndi_pair=1\n";
        if(filter)out<<"ndi_filter=1\n";
        if(poll)out<<"ndi_readback_poll=1\n";
        if(ndi)out<<"ndi_worker_wake="<<int(workerWake)<<"\n";
        if(ndi)out<<"ndi_auto_wake="<<int(autoWake)<<"\n";
        if(cadence)out<<"ndi_cadence=1\n";
        if(overlap)out<<"ndi_copy_overlap=1\n";
        if(copyQueue)out<<"ndi_copy_queue=1\n";
        if(prefetch)out<<"ndi_readback_prefetch=1\n";
        if(adaptiveReadback)out<<"ndi_adaptive_readback=1\n";
        out<<"fast_wake="<<int(wake)<<"\n";
        out<<"jpeg_restart="<<int(restart)<<"\n";
        if(traceInput)out<<"capture_trace=1\ntrace_fingerprint=1\n";
        out.close();AppError err;
        if(!out || !sender.start(L"sender",path.wstring(),err))return fail("sender start failed");
        sendingWindow=win;
        sendingPid=owner;
        sendingCaptureMode=captureMode;
        sendingMergeGuard=mergeGuard;
        sendingPointerPredict=predict;
        sendingTexture=texture;
        sendingPair=pairFilter;
        sendingFilter=filter;
        sendingPoll=poll;
        sendingAdaptiveReadback=adaptiveReadback;
        sendingWorkerWake=workerWake; sendingAutoWake=autoWake; sendingCadence=ndi?cadence:dxjpCadence;
        sendingMapped=dxjpMapped;
        sendingCropPool=cropPool;
        sendingGpuEvent=gpuEvent;
        sendingFence=fence;
        sendingEarlyRelease=earlyRelease;
        sendingInlineSubmit=inlineSubmit;
        sendingSpareCore=spareCore;
        sendingPerfCores=perfCores;
        sendingGpuYield=gpuYield;
        sendingBatch=batch;
        sendingFineTimer=fineTimer;
        sendingOverlap=ndi?overlap:dxjpCopy;
        sendingCopyQueue=copyQueue;
        sendingPrefetch=prefetch;
        sendingCaptureWake=captureWake;
        sendingWake=wake;
        sendingBoost=boost;
        sendingFlush=flush;
        sendingNdi=ndi;
        sendingRestart=restart;
        sendingDetail=detail;
        sendingPayload=ini.get("Sender","dxjp_payload")=="1400"?1400:1200;
        sending=true;
        Sleep(200);
        auto v=senderStatus();v["ok"]=v.at("running").asBool();
        if(traceInput)v["traceFile"]=wideToUtf8(path.wstring()+L".capture.csv");
        v["targetFps"]=fps;v["crop"]=crop;if(ndi)v["source"]="LanStream";else {v["port"]=port;v["quality"]=quality;}
        return v;
    }
    V stopTest(const char* origin,const V& args=V::object()){
        std::lock_guard<std::mutex> lock(mutex);
        if(args.contains("jobId") && (!args.at("jobId").isString() || args.at("jobId").asString().empty() ||
           args.at("jobId").asString()!=result.at("jobId").asString()))
            return fail("jobId mismatch");
        if(testing && !cancel){
            result["stopRequestedBy"]=origin;
            cancel=true;
        }
        return snapshotLocked();
    }
    V status(){
        std::lock_guard<std::mutex> lock(mutex);
        return snapshotLocked();
    }
    V snapshotLocked(){
        V v=result;v["running"]=testing.load();v["cancelling"]=testing && cancel;
        return v;
    }
    V startTest(const V& args){
        std::lock_guard<std::mutex> guard(launch);
        if(sending) senderStatus();
        if(active() || app.calibrating() || app.tuning() || app.targetVisible())return fail("job active");
        auto mode=args.at("mode").asString();
        if(mode!="loop" && mode!="release" && mode!="calibrate" && mode!="tune" &&
           mode!="adaptive" && mode!="rateplan" && mode!="assess" && mode!="scheduler" && mode!="capacity" && mode!="modes" && mode!="throughput" && mode!="matrix")return fail("unknown mode");
        std::vector<int> rates;
        if(args.contains("rates")){
            auto& values=args.at("rates").asArray();
            if(values.empty() || values.size()>8 || mode=="calibrate")return fail("invalid rates");
            for(auto& rate:values){
                int f=integer(PhoneTrial::arg("fps",rate),"fps",0,30,240);
                if(std::find(rates.begin(),rates.end(),f)!=rates.end())return fail("duplicate rate");
                rates.push_back(f);
            }
        }
        auto ini=settings();
        if(mode=="scheduler" && !args.at("compareRoot").asBool())return fail("scheduler requires compareRoot=true");
        if(mode=="adaptive" && (!rates.empty() || args.contains("quality") || args.at("compareRoot").asBool() ||
            args.at("protocol").asString()=="ndi"))return fail("adaptive requires automatic rates, UDP and non-ROOT");
        if(mode=="adaptive" || mode=="scheduler" || mode=="assess" || mode=="rateplan" || mode=="tune"){
            if((mode=="rateplan" || mode=="tune") && (args.contains("referenceFps") || args.contains("compareRoot") || args.contains("seconds") || args.contains("qualityFloor")))
                return fail("unsupported assessment options for tuning");
            if(mode=="tune" && !rates.empty() && args.contains("displayHz"))return fail("use explicit rates or displayHz");
            if(args.contains("displayHz"))ini.set("Automation","display_hz",std::to_string(integer(args,"displayHz",0,24,1000)));
            if(args.contains("qualityFloor"))ini.set("Automation","quality_floor",std::to_string(integer(args,"qualityFloor",70,70,88)));
            if(args.contains("compareRoot") && !args.at("compareRoot").isBool())return fail("invalid compareRoot");
            if(args.contains("seconds"))ini.set("Automation","assessment_seconds",std::to_string(integer(args,"seconds",300,180,3600)));
            if(args.contains("compareRoot"))ini.set("Automation","compare_root",args.at("compareRoot").asBool()?"1":"0");
            if(args.contains("referenceFps"))ini.set("Automation","reference_fps",std::to_string(integer(args,"referenceFps",165,60,240)));
            if((mode=="assess" || mode=="rateplan") && !rates.empty())return fail("assess uses automatic rates");
        }
        auto protocol=args.contains("protocol")?args.at("protocol").asString():"udp";
        if(protocol!="udp" && protocol!="ndi")return fail("bad protocol");
        if(args.contains("jpegRestart")){
            if(protocol!="udp" || !args.at("jpegRestart").isBool())return fail("jpegRestart requires UDP and boolean");
            ini.set("Sender","jpeg_restart",args.at("jpegRestart").asBool()?"1":"0");
        }
        if(args.contains("dxjpPayload")){
            const auto& size=args.at("dxjpPayload");
            if(protocol!="udp" || !size.isNumber() || (size.asDouble()!=1200 && size.asDouble()!=1400))
                return fail("dxjpPayload requires UDP and 1200 or 1400");
            ini.set("Sender","dxjp_payload",size.asDouble()==1400?"1400":"1200");
        }
        if(protocol=="ndi" && mode!="throughput" && mode!="modes")return fail("NDI: use throughput or modes");
        if(args.contains("verifyInput") && (!args.at("verifyInput").isBool() || mode!="throughput" ||
            (args.at("verifyInput").asBool() && !args.at("captureTrace").asBool())))
            return fail("verifyInput requires throughput, boolean and captureTrace=true");
        ini.set("Automation","bench_verify_input",args.at("verifyInput").asBool()?"1":"0");
        if(args.contains("modelId") && ((mode!="throughput" && mode!="tune") || !args.at("modelId").isString() ||
           args.at("modelId").asString().empty() || args.at("modelId").asString().size()>128))
            return fail("modelId requires throughput or tune and a nonempty local model id");
        if(args.contains("stability") && (mode!="tune" || !args.at("stability").isBool()))
            return fail("stability requires tune and a boolean");
        std::string gains;
        if(args.contains("gainPercent")){
            const auto& values=args.at("gainPercent").asArray();
            if(!args.at("stability").asBool() || values.empty() || values.size()>8)
                return fail("gainPercent requires stability=true and 1..8 percentages");
            std::vector<int> unique;
            for(const auto& v:values){
                int gain=integer(PhoneTrial::arg("gain",v),"gain",0,20,160);
                if(std::find(unique.begin(),unique.end(),gain)!=unique.end())return fail("duplicate gain");
                unique.push_back(gain);
                gains+=std::to_string(gain)+" ";
            }
        }
        ini.set("Automation","bench_gains",gains.empty()?"40 60 80 100":gains);
        if(args.contains("curveSoftness") && (!args.at("stability").asBool() ||
           !args.at("curveSoftness").isNumber() || args.at("curveSoftness").asDouble()<0 ||
           args.at("curveSoftness").asDouble()>.8))return fail("curveSoftness requires stability=true and 0..0.8");
        ini.set("Automation","bench_curve_softness",args.contains("curveSoftness")?std::to_string(args.at("curveSoftness").asDouble()):"inherit");
        if(args.contains("curveBend") && (!args.at("stability").asBool() ||
           !args.at("curveBend").isNumber() || std::abs(args.at("curveBend").asDouble())>.25))
            return fail("curveBend requires stability=true and -0.25..0.25");
        ini.set("Automation","bench_curve_bend",args.contains("curveBend")?std::to_string(args.at("curveBend").asDouble()):"inherit");
        ini.set("Automation","bench_stability",args.at("stability").asBool()?"1":"0");
        if(args.contains("requireZeroDrops") && (mode!="throughput" || !args.at("requireZeroDrops").isBool()))
            return fail("requireZeroDrops requires throughput and a boolean");
        ini.set("Automation","bench_model_id",args.at("modelId").asString());
        ini.set("Automation","bench_zero_drops",args.at("requireZeroDrops").asBool()?"1":"0");
        if(args.contains("fastWake") && (mode!="throughput" || !args.at("fastWake").isBool()))
            return fail("fastWake requires throughput and a boolean");
        ini.set("Automation","bench_fast_wake",args.contains("fastWake")?(args.at("fastWake").asBool()?"1":"0"):"inherit");
        if(args.contains("captureTrace") && (mode!="throughput" || !args.at("captureTrace").isBool()))
            return fail("captureTrace requires throughput and a boolean");
        ini.set("Automation","bench_capture_trace",args.at("captureTrace").asBool()?"1":"0");
        int seconds=integer(args,"sampleSeconds",60,10,180);
        if(args.contains("rootLowLatency") && ((mode!="throughput" && mode!="matrix") || !args.at("rootLowLatency").isBool()))
            return fail("rootLowLatency requires throughput or matrix and a boolean");
        if(args.contains("rootFloor") && (!args.at("rootFloor").isBool() || !args.at("rootLowLatency").asBool()))
            return fail("rootFloor requires rootLowLatency=true and a boolean");
        ini.set("Automation","bench_floor",args.contains("rootFloor") ? (args.at("rootFloor").asBool()?"1":"0") : "phone");
        ini.set("Automation","bench_root",args.contains("rootLowLatency") && args.at("rootLowLatency").asBool()?"1":"0");
        if(args.contains("gpuBoost")){
            if(!args.at("gpuBoost").isBool())return fail("gpuBoost must be boolean");
            ini.set("Sender","gpu_boost",args.at("gpuBoost").asBool()?"1":"0");
        }
        if(args.contains("jpegDetail")){
            if(!args.at("jpegDetail").isBool() || protocol!="udp" || mode=="calibrate")
                return fail("jpegDetail requires a UDP image test and a boolean value");
            ini.set("Sender","jpeg_detail",args.at("jpegDetail").asBool()?"1":"0");
        }
        if(args.contains("gpuFlush")){
            if(!args.at("gpuFlush").isBool())return fail("gpuFlush must be boolean");
            ini.set("Sender","gpu_flush",args.at("gpuFlush").asBool()?"1":"0");
        }
        if(mode=="matrix" && args.contains("quality"))return fail("matrix requires qualities, not quality");
        if(mode!="matrix" && (args.contains("qualities") || args.contains("modelIds")))return fail("matrix arguments only");
        ini.set("Automation","bench_quality",std::to_string(integer(args,"quality",88,70,100)));
        ini.set("Automation","bench_protocol",protocol);
        ini.set("Automation","bench_sample",std::to_string(seconds));
        if(args.contains("udpPolicy")){
            auto policy=args.at("udpPolicy").asString();
            if(policy!="auto" && policy!="system" && policy!="fast")return fail("bad udpPolicy");
            ini.set("Automation","udp_policy",policy);
        }
        if(worker.joinable())worker.join();
        {
            std::lock_guard<std::mutex> lock(mutex);
            LARGE_INTEGER now; QueryPerformanceCounter(&now);
            cancel=false;
            result=PhoneTrial::arg("mode",mode);result["events"]=V::array();
            result["jobId"]=std::to_string(GetCurrentProcessId())+"-"+std::to_string(now.QuadPart);
            testing=true;
        }
        try {
            worker=std::thread([this,mode,ini,rates,args](){
                int code=2;
                try{
                    if(mode=="matrix"){
                        code=matrix::run(ini,args,rates,cancel,[this](const std::wstring& s){app.log(s);},
                            [this](const V& v){
                                std::lock_guard<std::mutex> lock(mutex);
                                result["last"]=v;
                                if(v.at("phase").asString()!="matrix_progress"){
                                    auto& events=result["events"].asArray();
                                    if(events.size()>=96)events.erase(events.begin());
                                    events.push_back(v);
                                }
                                if(v.at("phase").asString()=="matrix_row")app.log(
                                  L"实测 "+std::to_wstring(v.at("mean").asDouble()).substr(0,6)+L" FPS");
                            });
                    }else code=benchmark(ini,mode,[this](const std::wstring& line){app.log(line);},&cancel,rates,
                        [this](const V& event){
                            std::lock_guard<std::mutex> lock(mutex);
                            result["last"]=event;
                            const auto& phase=event.at("phase").asString();
                            if(phase=="restore" || phase=="error")result["restored"]=event.at("restored");
                            if(phase=="tracking_rate_candidate")result["rateCandidates"].push_back(event);
                            if(phase=="trial_verdict")result["verdicts"].push_back(event);
                            if(phase=="performance" && event.contains("display")){
                            auto key=std::to_string(event.at("fps").asInt())+event.at("display").asString();
                            auto& group=result["modes"][key];
                            auto n=group.at("windows").asInt();
                            auto mean=[&](const std::string& field,double x){
                                group[field]=(group.at(field).asDouble()*n+x)/(n+1);
                            };
                            mean("inferenceFps",event.at("inferenceFps").asDouble());
                            for(const auto& metric:event.at("metrics").asArray())
                                mean(metric.at("stage").asString(),metric.at("mean").asDouble());
                            group["windows"]=n+1;
                        }
                        if(phase!="performance" && phase!="snapshot")result["events"].push_back(event);
                        });
                }catch(const std::exception& e){
                    std::lock_guard<std::mutex> lock(mutex);result["error"]=e.what();
                }
                std::lock_guard<std::mutex> lock(mutex);
                result["exitCode"]=code;result["passed"]=code==0;testing=false;
            });
        }catch(...){testing=false;throw;}
        return status();
    }
public:
    V matrixFromGui(){
        auto args=PhoneTrial::arg("mode","matrix");
        args["sampleSeconds"]=12;
        return startTest(args);
    }
    void cancelFromGui(){stopTest("gui");}
    V testFromGui(const std::string& mode){
        auto args=PhoneTrial::arg("mode",mode);
        if(mode=="tune")args["stability"]=true;
        return startTest(args);
    }
    bool testRunning()const{return testing;}
    explicit DesktopJobs(Automation& owner):app(owner){}
    bool active()const{return testing || sending;}
    std::atomic<bool> manual{false};
    void close(){
        stopTest("shutdown");if(worker.joinable())worker.join();
        AppError err;sender.stop(err);sending=false;
    }
    void install(const std::wstring& path){
        config=path;
        app.stopJobs=[this]{close();};
        app.registerJobs=[this](McpServer& server,std::vector<McpToolSpec>& specs){
            config=guiConfigPath();
            server.blocked=[this](const std::string& name){
                if(name.rfind("pc_sender_",0)==0 || name.rfind("pc_bench_",0)==0)
                    return manual && name.find("_start")!=std::string::npos;
                return testing && name!="pc_status" && name!="pc_logs" && name!="pc_mouse_status";
            };
            auto add=[&](std::string name,std::string desc,McpServer::Handler handler,std::string fields="{}"){
                V schema=PhoneTrial::arg("type","object");
                schema["properties"]=V::parse(fields);
                schema["additionalProperties"]=false;
                if(name=="pc_bench_start"){schema["required"]=V::array();schema["required"].push_back("mode");}
                specs.push_back({name,desc,schema});
                server.setHandler(name,[handler,schema](const V& a){
                    for(const auto& field:a.asObject())
                        if(!schema.at("properties").contains(field.first))return fail("unknown argument");
                    return handler(a);
                });
            };
            add("pc_sender_start","Send DXJP to saved phone or publish NDI LanStream on LAN (protocol=ndi). wgcCropPool clips unused right and bottom edges of the frame pool (WGC modes 1/3 only, experimental, stops on failure without DXGI fallback). dxgiPerfCores selects performance CPU sets on eligible hybrid PCs for the capture thread (disable fastWake). dxgiGpuYield lowers only capture device GPU priority (disable gpuBoost). Both are optional UDP mode 0 experiments without COPY. Check sender logs for driver or service fallback. dxgiFence uses a per-copy fence. dxgiEarlyRelease returns the desktop frame after crop submission. Both require dxjpGpuEvent=true, UDP mode 0, no mapped readback. dxjpGpuEvent waits for a D3D11 completion event before Map (UDP only, modes 0/1/3, enables gpuFlush, no dxjpCopyOverlap, default false). dxjpMappedReadback keeps DXGI staging pixels mapped until JPEG encoding ends (UDP only, captureMode=0, incompatible with dxjpCopyOverlap, default false). Defaults to phone model/UDP port, JPEG 88 and display Hz (max 240). Provide crop and port for offline use. captureMode: 0 DXGI, 1 Windows Graphics Capture without cursor (may show border, DXGI fallback), 3 explicit WGC window (requires positive captureWindow HWND and capturePid, stops on loss, no desktop fallback), 4 opt-in LanStream shared D3D11 surface (same window arguments, same GPU, exact crop, no fallback, requires a cooperating publisher). UDP only: dxjpCopyOverlap requests independent D3D12 copy plus sender wait. dxjpCadence tolerates early new frames at high refresh. Both default off. fastWake requests above-normal capture and sender thread priorities for this run. ndiCaptureWake raises only capture priority and requires fastWake=false. Experimental ndiFilter or ndiPair (mutually exclusive) alters BGR by up to 4 levels to reduce bandwidth (NDI only, off by default). ndiTexture: 0 BGRX (default), 1 UYVY, 2 UYVY with bounded luma smoothing (NDI only, AVX2, crop multiple of 16 up to 576, no ndiFilter/ndiPair). Optional ndiReadbackPoll enables GPU flush and up to 500 us of polling before blocking Map (NDI only, higher CPU use). ndiAdaptiveReadback backs off repeated failed polls during GPU contention (requires ndiReadbackPoll=true, default false). ndiWorkerWake samples thread cycles during 32 synchronous calls, defaults on with ndiAutoWake up to 200 fps. ndiAutoWake defaults on for NDI, attempts writer scheduling without elevation and defaults fastWake on unless capture-only. ndiCadence accepts new frames up to one period early at native or lower display refresh, otherwise a quarter period (NDI only, default false). ndiCopyOverlap waits on the sender thread (requires ndiCopyQueue=true, default false). Experimental ndiCopyQueue requests D3D12 COPY with D3D11 fallback (NDI only, default false). Independent ndiReadbackPrefetch prefetches unpadded surfaces during CPU copy (NDI only, default false).",
                [this](const V& a){return startSender(a);},
                R"({"ndiWorkerWake":{"type":"boolean"},"ndiAutoWake":{"type":"boolean"},"ndiCaptureWake":{"type":"boolean"},"captureMode":{"type":"integer","enum":[0,1,3,4]},"captureWindow":{"type":"integer","minimum":1,"maximum":2147483647},"capturePid":{"type":"integer","minimum":1,"maximum":2147483647},"wgcCropPool":{"type":"boolean"},"dxgiFence":{"type":"boolean"},"dxgiEarlyRelease":{"type":"boolean"},"dxgiInlineSubmit":{"type":"boolean","description":"DXGI fine timer UDP only. Ask the capture D3D11 driver to avoid internal threading. Default off."},"dxgiSpareCore":{"type":"boolean","description":"Experimental UDP 240 FPS DXGI fine timer only. Exclude CPU 0 and siblings for this sender. Requires one processor group, at least 7 physical cores, fastWake and dxgiPerfCores off. Default off."},"dxgiPerfCores":{"type":"boolean"},"dxgiGpuYield":{"type":"boolean"},"dxjpBatch":{"type":"boolean","description":"UDP only. Group up to eight DXJP packets per socket write when supported."},"dxgiFineTimer":{"type":"boolean","description":"Temporary 0.5 ms timer request while target and display are both at least 165 Hz. UDP DXGI mode 0, dxjpCadence and dxjpGpuEvent required. May increase system wakeups. For 320 standard JPEG 88 with restart at 165 or 240 fps without other scheduling options, omitting both dxjpMappedReadback and dxgiGpuYield enables both. Set either explicitly to disable pairing. Status reports the request. Check sender log for effective support."},"dxjpGpuEvent":{"type":"boolean"},"dxjpMappedReadback":{"type":"boolean"},"dxjpCopyOverlap":{"type":"boolean"},"dxjpCadence":{"type":"boolean"},"dxgiPointerPredict":{"type":"boolean","description":"Predict cursor conflicts from DXGI timestamps. UDP mode 0, dxjpCadence=true, dxgiMergeGuard=false. Only at native refresh."},"dxgiMergeGuard":{"type":"boolean","description":"Optional native-refresh DXGI pacing after pointer and merged updates. UDP mode 0 with dxjpCadence only. Trades latency for fewer missed frames."},"ndiTexture":{"type":"integer","enum":[0,1,2]},"ndiPair":{"type":"boolean"},"ndiFilter":{"type":"boolean"},"ndiReadbackPoll":{"type":"boolean"},"ndiAdaptiveReadback":{"type":"boolean"},"ndiCadence":{"type":"boolean"},"ndiCopyOverlap":{"type":"boolean"},"ndiCopyQueue":{"type":"boolean"},"ndiReadbackPrefetch":{"type":"boolean"},"fastWake":{"type":"boolean"},"traceInput":{"type":"boolean"},"protocol":{"type":"string","enum":["udp","ndi"]},"jpegRestart":{"type":"boolean"},"dxjpPayload":{"type":"integer","enum":[1200,1400]},"jpegDetail":{"type":"boolean"},"gpuFlush":{"type":"boolean"},"gpuBoost":{"type":"boolean"},"fps":{"type":"integer","minimum":1,"maximum":240},"port":{"type":"integer"},"quality":{"type":"integer","minimum":70,"maximum":100},"crop":{"type":"integer"}})");
            add("pc_ndi_io_wake","After NDI streaming starts, sample this sender's AFD activity for 650 ms. Raise only the dominant writer to above normal until sender exits. Requires Windows trace access.",[this](const V&){return tuneNdiIo();});
            add("pc_sender_status","MCP sender, Windows pointer speed (1-20) and acceleration, rate, requested scheduling, log and cumulative captureCounters after first stats. dxgiMerged counts desktop updates, not target frame loss. queueReplaced is part of dropped. predictionWaits is part of mergeWaits. predictionBypasses counts immediate capture decisions. Optional DXGI captureRate reports pre-throttle arrivals, observing/inputLimited/outputLimited and suggested tryFps only. No source or phone loss inference.",[this](const V&){std::lock_guard<std::mutex> guard(launch);return senderStatus();});
            add("pc_sender_stop","Stop MCP sender only. Returns captureCountersFinal=true with final counts on graceful shutdown. cancelledOnStop excludes work from dropped when the queue stops.",[this](const V&){
                std::lock_guard<std::mutex> guard(launch);
                const bool owned=sender.running();
                AppError err;if(!sender.stop(err))return fail("stop failed");return senderStatus(owned);});
            add("pc_bench_start","adaptive measures capacity then moves the mouse for paired eight-scene trials. No clicks. F1 stops. rateplan tests phone throughput at the display ceiling without moving the mouse or saving. tune without rates uses the measured plan. tune stability=true moves the mouse to compare slow/fast, stop and motionCurve on/off; gainPercent=100 means 1x, optional curveSoftness and curveBend; no automatic write. throughput/tune: optional modelId temporarily switches local model and restores it. requireZeroDrops rejects any observed window drops. matrix sweeps local models x qualities x rates on UDP, restores selection. scheduler (requires compareRoot=true), assess, modes, capacity, throughput do not move mouse. Poll status.",
                [this](const V& a){return startTest(a);},
                R"({"protocol":{"type":"string","enum":["udp","ndi"]},"jpegRestart":{"type":"boolean"},"dxjpPayload":{"type":"integer","enum":[1200,1400]},"modelId":{"type":"string","minLength":1,"maxLength":128},"gainPercent":{"type":"array","minItems":1,"maxItems":8,"uniqueItems":true,"items":{"type":"integer","minimum":20,"maximum":160}},"stability":{"type":"boolean"},"curveSoftness":{"type":"number","minimum":0,"maximum":0.8},"curveBend":{"type":"number","minimum":-0.25,"maximum":0.25},"requireZeroDrops":{"type":"boolean"},"fastWake":{"type":"boolean"},"captureTrace":{"type":"boolean"},"verifyInput":{"type":"boolean"},"jpegDetail":{"type":"boolean"},"gpuFlush":{"type":"boolean"},"gpuBoost":{"type":"boolean"},"quality":{"type":"integer","minimum":70,"maximum":100},"rootLowLatency":{"type":"boolean"},"rootFloor":{"type":"boolean"},"sampleSeconds":{"type":"integer","minimum":10,"maximum":180},"modelIds":{"type":"array","items":{"type":"string"}},"qualities":{"type":"array","items":{"type":"integer","minimum":70,"maximum":100}},"mode":{"type":"string","enum":["matrix","calibrate","loop","release","tune","throughput","modes","capacity","assess","rateplan","adaptive","scheduler"]},"displayHz":{"type":"integer","minimum":24,"maximum":1000},"qualityFloor":{"type":"integer","minimum":70,"maximum":88},"seconds":{"type":"integer","minimum":180,"maximum":3600},"compareRoot":{"type":"boolean"},"referenceFps":{"type":"integer","minimum":60,"maximum":240},"udpPolicy":{"type":"string","enum":["auto","system","fast"]},"rates":{"type":"array","items":{"type":"integer","minimum":30,"maximum":240},"maxItems":8}})");
            add("pc_bench_status","Progress, events, rateCandidates after restoration and final passed flag. Single-rate candidates are not an all-rate recommendation.",[this](const V&){return status();});
            add("pc_bench_stop","Cancel current test, optional string jobId prevents stale stops. Poll until restored.",[this](const V& args){return stopTest("mcp",args);},R"({"jobId":{"type":"string","minLength":1}})");
        };
    }
};
}
