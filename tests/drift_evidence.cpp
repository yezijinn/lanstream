#include "../src/automation/drift_evidence.h"
#include <cassert>
#include <iostream>

int main(){
    automation::DriftEvidence d;
    for(int i=0;i<1000;i++)d.add(i%2 ? 1 : -1);
    assert(!d.valid());
    d.add(-200);
    assert(!d.valid());
    d.add(62);
    assert(!d.valid());
    d.add(1);
    assert(d.valid());
    // Optional replay of one pre-filtered HID interval (dx per line).
    automation::DriftEvidence replay;
    int dx;
    while(std::cin>>dx)replay.add(dx);
    std::cout<<replay.left<<" "<<replay.right<<" "<<replay.valid()<<"\n";
}
