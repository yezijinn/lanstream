#include "../src/automation/mcp_client.h"
#include <iostream>
#include <thread>
#include <chrono>
int main(int argc,char** argv){
    if(argc!=3)return 1;
    automation::McpClient c;
    std::string why;
    if(!c.connect(argv[1],std::stoi(argv[2]),"local-test",&why) || c.session()!="test-151")return 2;
    const auto args=automation::json::Value::object();
    auto status=[&](){
        auto r=c.call("mouse_status",args,&why);
        return why.empty() && r.at("ok").asBool(false);
    };
    if(!status() || !status())return 3;
    std::this_thread::sleep_for(std::chrono::milliseconds(1300));
    if(!status())return 4;
    for(int i=0;i<5;i++){
        c.call("mouse_raw_move",args,&why);
        if(why.empty()){std::cerr<<"unexpected success "<<i;return 5;}
        if(!status()){std::cerr<<"no recovery "<<i<<" "<<why;return 6;}
    }
    return 0;
}
