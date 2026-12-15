#include "../src/automation/bench_category.h"
#include <iostream>

using automation::json::Value;
static int checked = 0;

static void verify(Value count, Value rules, bool allowed) {
    bool ok = true;
    try { automation::checkBenchCategory(count, rules); }
    catch(const std::runtime_error&) { ok=false; }
    ++checked;
    if (allowed != ok) throw std::runtime_error("wrong preflight decision");
}

int main() {
    verify(5,"[]",true);
    verify(2,"[]",false);
    verify(1,"[]",false);
    verify(3,"[]",true);
    verify(0,"[]",true); // unknown in legacy model information
    verify(Value(),"[]",true);
    verify(5,"[[2,false,null,null,true,0,0,1,1]]",false);
    verify(5,"[[2,false,null,null,true,0,0,1,1,10]]",false);
    verify(3,"[[2,true,null,null,false,0,0,1,1]]",true);
    verify(5,Value::parse("[[0,false,null,null,true,0,0,1,1]]"),true);
    verify(5,Value::parse("[[2,false,null,null,true,0,0,1,1]]"),false);
    verify(5,"bad",false);
    verify(5,"[[2]]",false);
    verify(5,"[[2,0,null,null,true,0,0,1,1]]",false);
    std::cout << checked << " bench category checks passed\n";
}
