#include "../src/automation/cross_validation.h"
#include <cassert>
#include <cstdio>
using namespace automation;
int main(){
    assert(cappedPeak({6,6,6,6,7,10},3)==7);
    assert(cappedPeak({6,6,6,6,10,10},3)==10);
    assert(cappedPeak({6,6,6,6,7,14},3)==11);
    CrossRow reference;
    reference.values[0]=1.05;
    std::vector<CrossRow> picked;
    reference.eligible=false;
    includeReference(picked,{reference},1.05);
    assert(picked.empty());
    reference.eligible=true;
    includeReference(picked,{reference},1.05);
    includeReference(picked,{reference},1.05);
    assert(picked.size()==1 && picked[0].center==-1);
    std::vector<CrossRow> rows;
    for(int i=0;i<5;++i){
        CrossRow r;
        r.index=i;
        r.values[0]=i;
        r.cost=10+i;
        r.spread=3;
        rows.push_back(r);
    }
    int n=0;
    do{
        auto finals=shortlist(rows);
        assert(finals.size()==3 && finals[2].index==2);
        double margin=0;
        assert(selectCross(finals,margin).index==1 && margin==1.5);
        assert(selectCross(shortlist(rows),margin,true).index==0);
        for(auto field:{&CrossRow::over,&CrossRow::fly,&CrossRow::wall,&CrossRow::tail}){
            auto copy=finals;
            copy[1].*field=1;
            assert(selectCross(copy,margin).index==1);
            copy[1].*field=1.01;
            assert(selectCross(copy,margin).index==0);
        }
        finals[0].spread=finals[1].spread=.1;
        assert(selectCross(finals,margin).index==0);
        finals[0].eligible=finals[2].eligible=false;
        try{selectCross(finals,margin);assert(false);}catch(const std::runtime_error&){}
        ++n;
    }while(std::next_permutation(rows.begin(),rows.end(),lowerCost));
    assert(n==120);
    rows[1].values=rows[0].values;
    rows[2].eligible=false;
    assert(shortlist(rows)[1].index==3);
    // A unity anchor outside the top three may only win within
    // measured noise and when every tail guard independently passes.
    rows.clear();
    for(int i=0;i<5;++i){
        CrossRow r;
        r.index=i;
        r.values[0]=i*.25;
        r.cost=10+i*.2;
        r.spread=1;
        rows.push_back(r);
    }
    n=0;
    do{
        auto standard=shortlist(rows);
        auto extended=shortlist(rows,true);
        assert(standard.size()==3 && extended.size()==4);
        double margin=0;
        assert(selectCross(extended,margin).index==4);
        assert(selectCross(shortlist(rows),margin,true).index==0);
        for(auto field:{&CrossRow::over,&CrossRow::fly,&CrossRow::wall,&CrossRow::tail}){
            auto copy=extended;
            copy.back().*field=1.001;
            assert(selectCross(copy,margin).index!=4);
        }
        extended.back().cost=11.01;
        assert(selectCross(extended,margin).index!=4);
        ++n;
    }while(std::next_permutation(rows.begin(),rows.end(),lowerCost));
    assert(n==120);
    printf("PASS 120 independent anchor permutations and boundary exclusions\n");
    printf("PASS %d permutations, all four guards, noise cap, duplicate and invalid rows\n",n);
}
