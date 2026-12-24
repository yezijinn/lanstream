#include "../src/automation/tune_repeat.h"
#include <cassert>
#include <iostream>

int main(){
    using namespace automation;
    assert(sceneTail({})==0.);
    assert(sceneTail({3.})==3.);
    std::vector<double> a(37,4.);
    a.push_back(8.);
    a.push_back(10.);
    auto b=a;
    b.insert(b.begin(),4.);
    auto rank=[](const auto& x){return x[x.size()-1-x.size()/20];};
    assert(rank(a)==8. && rank(b)==4.);
    const double jump=std::abs(sceneTail(a)-sceneTail(b));
    assert(jump<.2);
    assert(repeatCost(10.,16.)>repeatCost(12.,13.));
    for(int i=1;i<500;++i){
        const auto x=static_cast<double>(i);
        assert(std::abs(repeatCost(x,x)-x)<1e-9);
        assert(repeatCost(1.,x)==repeatCost(x,1.));
        assert(repeatCost(x,x+1.)>repeatCost(x,x));
        std::vector<double> series(static_cast<std::size_t>(i),x);
        assert(sceneTail(series)==x);
        series.back()+=1.;
        assert(sceneTail(series)>=x && sceneTail(series)<=x+1.);
    }
    std::cout<<"PASS 39/40 nearest-rank step=4 tail step="<<jump<<" and 499 sizes\n";
}
