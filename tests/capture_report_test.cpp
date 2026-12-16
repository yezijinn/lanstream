#include "../src/automation/json.h"
namespace automation {
inline std::string wideToUtf8(const std::wstring&){return "trace";}
}
#include "../src/automation/capture_report.h"
#include <iostream>
int main(int argc,char** argv){
    using namespace automation;
    if(argc<2)return 1;
    const auto file=std::filesystem::path(argv[1]);
    if(std::filesystem::exists(file))return 2;
    auto read=[&](const std::string& tail){
        std::ofstream f(file);
        for(int n:{100,200}){
            f<<n<<','<<n<<','<<n+6<<','<<n+9<<",1,0,1,"<<n+4<<','<<n<<','<<n+3
             <<','<<n+5<<','<<n+1<<','<<n+1<<','<<n+2<<','<<n+3<<",250";
            if(tail=="ok")f<<','<<n+7<<",16800,12";
            else f<<tail;
            f<<'\n';
        }
        f.close();
        return captureReport(file,100,201,false);
    };
    if(!read("").at("valid").asBool())return 3;
    auto v=read("ok");
    if(!v.at("valid").asBool() || v.at("firstSendP95Us").asInt()!=1)return 4;
    for(auto s:{",",",107",",107,1",",109,0,1",",98,100,2",",107,1,1,0",",x,2,1"})
        if(read(s).at("malformed").asInt()!=2)return 5;
    std::filesystem::remove(file);
    for(int i=2;i<argc;++i){
        auto result=captureReport(argv[i],0,999999999999999LL,false);
        if(result.at("malformed").asInt() || !result.at("sentFrames").asInt())return 6;
        std::cout<<argv[i]<<" parsed "<<result.at("sentFrames").asInt()<<'\n';
    }
    return 0;
}
