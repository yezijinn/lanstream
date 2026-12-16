#pragma once
#include <algorithm>
#include <charconv>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <vector>

namespace automation {
inline long long captureClockUs(){
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

// CSV v2 (16 fields) or DXJP v3 (19 fields). Only completed frames captured inside the throughput interval.
// The sender may be terminated with an unflushed tail. Report coverage.
inline json::Value captureReport(const std::filesystem::path& path, long long begin, long long end, bool verifyInput){
    std::ifstream file(path);
    auto out=json::Value::object();
    out["file"]=wideToUtf8(path.wstring());
    std::string line;
    long long previous=0,gap=0,peak=-1,first=0,last=0;
    long long priorCapture=0, priorTail=0, maxAcquireGap=0, maxAcquireSeq=0, sent=0;
    int bad=0, revisions=0, transitions=0, previousRevision=0;
    std::vector<long long> samples, firstCalls;
    while(std::getline(file,line)){
        if(line.rfind("input,",0)==0){++revisions;continue;}
        long long x[19]{};
        const char* cur=line.data();
        const char* stop=cur+line.size();
        int fields=0;
        bool valid=false;
        while(fields<19){
            auto r=std::from_chars(cur,stop,x[fields]);
            if(r.ec!=std::errc() || x[fields]<0)break;
            ++fields;
            if(r.ptr==stop){valid=fields==16 || fields==19;break;}
            if(*r.ptr!=',')break;
            cur=r.ptr+1;
        }
        // First send can fail before a return timestamp is available.
        if(fields==19 && (x[17]==0 || x[18]==0 ||
           ((x[4] || x[16]) && (x[16]<x[2] || x[16]>x[3]))))valid=false;
        if(!valid || !(x[1]<=x[8] && x[8]<=x[11] && x[11]<=x[12] && x[12]<=x[13] &&
             x[13]<=x[9] && x[9]<=x[14] && x[14]<=x[7] && x[7]<=x[10] &&
             x[10]<=x[2] && x[2]<=x[3])){++bad;continue;}
        if(x[1]<begin || x[1]>=end)continue;
        if(verifyInput){
            if(revisions==0)++bad;
            if(first && previousRevision!=revisions){
                if(!transitions)out["firstChangedSeq"]=x[0];
                ++transitions;
            }
            previousRevision=revisions;
        }
        if(!first)first=x[1];
        last=x[1];
        if(x[4]){
            ++sent;
            if(fields==19)firstCalls.push_back(x[16]-x[2]);
            if (previous && x[3]-previous>gap) {
                gap=x[3]-previous;
                out["gapEndSeq"]=x[0];
                out["gapAtUs"]=x[1]-begin;
                out["gapCaptureDeltaUs"]=x[1]-priorCapture;
                out["gapPreviousTailUs"]=priorTail;
                out["gapReadbackUs"]=x[9]-x[8];
                out["gapQueueUs"]=x[10]-x[7];
                out["gapEncodeUs"]=x[2]-x[10];
                out["gapSocketUs"]=x[3]-x[2];
                out["gapTailUs"]=x[3]-x[1];
                out["gapAccumulatedFrames"]=x[6];
            }
            if(priorCapture && x[1]-priorCapture>maxAcquireGap){
                maxAcquireGap=x[1]-priorCapture;maxAcquireSeq=x[0];
            }
            priorCapture=x[1];
            priorTail=x[3]-x[1];
            previous=x[3];
        }
        const auto duration=x[9]-x[8];
        samples.push_back(duration);
        if(duration>peak){
            peak=duration;
            out["peakSeq"]=x[0];out["readbackMaxUs"]=duration;
            out["copyUs"]=x[11]-x[8];out["flushUs"]=x[12]-x[11];
            out["recycleUs"]=x[13]-x[12];out["mapUs"]=x[9]-x[13];
            out["readbackCycles"]=x[15];out["unpackUs"]=x[14]-x[9];
        }
    }
    if(verifyInput){
        out["inputChanges"]=transitions;
        out["inputStable"]=bad==0 && first && !transitions;
    }
    out["malformed"]=bad;out["maxSendGapUs"]=gap;
    out["maxCaptureGapUs"]=maxAcquireGap;
    out["maxCaptureGapSeq"]=maxAcquireSeq;
    out["sentFrames"]=sent;
    if(last>first && sent>=2)out["sentFps"]=(sent-1)*1000000.0/(last-first);
    out["samples"]=static_cast<int>(samples.size());
    out["spanUs"]=last-first;
    out["valid"]=bad==0 && end>begin && last-first>=(end-begin)*95/100;
    if(!firstCalls.empty()){
        std::sort(firstCalls.begin(),firstCalls.end());
        out["firstSendP95Us"]=firstCalls[(firstCalls.size()*95-1)/100];
        out["firstSendSamples"]=static_cast<long long>(firstCalls.size());
    }
    if(!samples.empty()){
        std::sort(samples.begin(),samples.end());
        out["readbackP95Us"]=samples[(samples.size()*95-1)/100];
    }
    return out;
}
}
