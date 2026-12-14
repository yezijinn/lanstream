#include "../src/automation/sample_windows.h"
#include <iostream>
using namespace automation;
using V=json::Value;
static V window(int at,int fps=240) {
    V w=V::object(),m=V::object();
    w["at"]=at;w["protocol"]="udp";w["size"]="320x320";w["frames"]=180;
    w["inferenceFps"]=fps;
    for(auto k:{"missingSequences","encodedOverwrites","decodedOverwrites","rejectedJpeg"})w[k]=0;
    m["stage"]="fragment_to_result_ms";m["p95"]=4.5;
    w["metrics"]=V::array();w["metrics"].push_back(m);
    return w;
}
int main(){
    auto ingest=[](SampleWindows& s,V::Array a){
        V v=V::object();v["samples"]=std::move(a);
        s.ingest(v,[](const char*,const V&){});
    };
    SampleWindows s(320,false,1);
    auto slow=window(3,190);slow["encodedOverwrites"]=2;
    ingest(s,{window(1,80),window(2)});
    ingest(s,{window(2),slow,window(4)});
    ingest(s,{slow,window(4)});
    if(s.count!=3 || s.low!=190 || s.drops!=2 || s.passes(3,240))return 1;
    ingest(s,{window(6)});
    if(s.complete(1) || s.gaps!=1)return 2;
    SampleWindows t(320,false,0);
    ingest(t,{window(1,228)});
    if(!t.passes(1,240)||t.passes(2,240))return 3;
    auto invalid=window(2);invalid["metrics"]=V::array();
    auto bad=window(3);bad["missingSequences"]=V();
    auto wrong=window(4);wrong["size"]="256x256";
    ingest(t,{window(1),invalid,bad,wrong});
    if(t.invalid!=3 || t.complete(1))return 4;
    SampleWindows mixed(320,false,0);
    ingest(mixed,{window(10,120),window(20,240)});
    if(std::abs(mixed.sustained()-160)>1e-6)return 5;
    auto partial=window(30);partial["frames"]=180.5;
    auto fake=window(40);fake["metrics"][0]["p95"]=true;
    auto invalidRate=window(50);invalidRate["inferenceFps"]=true;
    ingest(mixed,{window(20),partial,fake,invalidRate});
    if(mixed.invalid!=3 || mixed.count!=2)return 6;
    std::cout<<"PASS sustained FPS, fractional frames and boolean metric rejection\n";
    std::cout<<"PASS stale, overlap, slow, drops, gaps, boundary, coverage, P95, counter, size\n";
}
