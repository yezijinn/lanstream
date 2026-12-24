#pragma once
#include <windows.h>
#include "json.h"

namespace automation {
// Windows pointer ballistics only. Hardware DPI cannot be inferred from this.
struct PointerSettings {
    int speed=0;
    int mouse[3]{};
    bool valid=false;
    static PointerSettings read(){
        PointerSettings p;
        p.valid=SystemParametersInfoW(SPI_GETMOUSESPEED,0,&p.speed,0) &&
            SystemParametersInfoW(SPI_GETMOUSE,0,p.mouse,0) && p.speed>=1 && p.speed<=20;
        return p;
    }
    bool matches(const PointerSettings& other) const {
        return valid && other.valid && speed==other.speed && mouse[0]==other.mouse[0] &&
            mouse[1]==other.mouse[1] && mouse[2]==other.mouse[2];
    }
    json::Value describe() const {
        auto data=json::Value::object();
        data["available"]=valid;
        if(valid){
            data["speed"]=speed;
            data["threshold1"]=mouse[0];data["threshold2"]=mouse[1];
            data["acceleration"]=mouse[2];
        }
        return data;
    }
};
}
