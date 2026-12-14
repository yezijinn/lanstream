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

// CSV v2. Only completed frames captured inside the throughput interval.
// The sender may be terminated with an unflushed tail. Report coverage.
inline json::Value captureReport(const std::filesystem::path& path, long long begin, long long end, bool verifyInput){
    std::ifstream file(path);
    auto out=json::Value::object();
    out["file"]=wideToUtf8(path.wstring());
    std::string line;
    long long previous=0,gap=0,peak=-1,first=0,last=0;
    int bad=0, revisions=0, transitions=0, previousRevision=0;
    std::vector<long long> samples;
    while(std::getline(file,line)){
        if(line.rfind("input,",0)==0){++revisions;continue;}
        long long x[16]{};
        const char* cur=line.data();
        const char* stop=cur+line.size();
        bool valid=true;
        for(int i=0;i<16;++i){
            auto r=std::from_chars(cur,stop,x[i]);
            if(r.ec!=std::errc() || x[i]<0 ||
               (i==15 ? r.ptr!=stop : r.ptr==stop || *r.ptr!=',')){valid=false;break;}
            if(i<15)cur=r.ptr+1;
        }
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
            if(previous && x[3]-previous>gap){gap=x[3]-previous;out["gapEndSeq"]=x[0];}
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
    out["samples"]=static_cast<int>(samples.size());
    out["spanUs"]=last-first;
    out["valid"]=bad==0 && end>begin && last-first>=(end-begin)*95/100;
    if(!samples.empty()){
        std::sort(samples.begin(),samples.end());
        out["readbackP95Us"]=samples[(samples.size()*95-1)/100];
    }
    return out;
}
}
