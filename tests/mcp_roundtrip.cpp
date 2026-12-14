// Link with all src/automation/*.cpp and winhttp/ws2_32/user32/gdi32/winmm/ole32/windowscodecs.
#include "../src/automation/automation.h"
#include <iostream>
#include "../src/automation/tracking_hint.h"

static bool checkHints(){
    auto row=automation::json::Value::object();
    row["staticMoves"]=0;row["tailMoves"]=0;row["maxSnapshotMs"]=150;
    row["maxGapMs"]=100;row["probes"]=7;row["fixedFresh"]=true;
    row["invalidProbes"]=0;row["moves"]=1;row["curveOK"]=true;
    auto has=[&](const wchar_t* part){
        return std::wstring(automation::trackingHint(row)).find(part)!=std::wstring::npos;
    };
    if(!has(L"轨迹"))return false;
    row["curveOK"]=false;if(!has(L"曲线"))return false;
    row["moves"]=0;if(!has(L"输出线"))return false;
    row["fixedFresh"]=false;if(!has(L"识别"))return false;
    row["maxSnapshotMs"]=151;if(!has(L"采样"))return false;
    row["tailMoves"]=1;return has(L"急停");
}
int main(int argc, char** argv) {
    if(!checkHints())return 3;
    if(argc!=2) return 2;
    automation::Automation app;
    std::string error;
    if(!app.startServer(std::stoi(argv[1]),"",&error)){std::cerr<<error;return 1;}
    std::cout<<"ready"<<std::endl;
    std::string command;
    std::getline(std::cin,command);
    app.stopServer();
    return 0;
}
