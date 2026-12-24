#pragma once
#include "tune_repeat.h"
#include <array>
#include <stdexcept>

namespace automation {
struct CrossRow {
    std::size_t index=0;
    std::array<double,6> values{};
    double cost=0,spread=0,center=0,tail=0,over=0,fly=0,wall=0;
    bool eligible=true;
};
inline double middle(std::vector<double> v){
    std::sort(v.begin(),v.end());
    return (v[(v.size()-1)/2]+v[v.size()/2])*.5;
}
// Use ranks, not raw units. A derivative in thousandths must not disappear
// behind an output limit expressed in whole mouse counts.
inline void rankCenter(std::vector<CrossRow>& rows){
    for(auto& r:rows){
        r.center=0;
        for(std::size_t k=0;k<r.values.size();++k){
            int balance=0;
            for(const auto& x:rows)balance+=(x.values[k]<r.values[k])-(x.values[k]>r.values[k]);
            r.center+=std::abs(balance);
        }
    }
}
inline bool lowerCost(const CrossRow& a,const CrossRow& b){
    if(a.cost!=b.cost)return a.cost<b.cost;
    return a.values<b.values;
}
inline std::vector<CrossRow> shortlist(std::vector<CrossRow> rows,bool neutral=false){
    std::sort(rows.begin(),rows.end(),lowerCost);
    std::vector<CrossRow> distinct;
    for(auto r:rows)if(r.eligible && std::none_of(distinct.begin(),distinct.end(),
        [&](const auto& x){return x.values==r.values;}))distinct.push_back(r);
    if(distinct.size()<2)throw std::runtime_error("可用的双轴组合不足两组，请检查目标和盒子反馈");
    rankCenter(distinct);
    auto central=[](const auto& a,const auto& b){
        return a.center!=b.center?a.center<b.center:lowerCost(a,b);
    };
    if(distinct.size()>3){
        auto third=std::min_element(distinct.begin()+2,distinct.end(),central);
        std::iter_swap(distinct.begin()+2,third);
        // Keep the unchanged gain anchor even if the first sweep was noisy.
        auto anchor=[](const CrossRow& r){
            return r.values[0]==1. && r.values[4]==0 && r.values[5]==0;
        };
        auto it=std::find_if(distinct.begin(),distinct.end(),anchor);
        const bool extra=neutral && it!=distinct.end() && it>=distinct.begin()+3;
        if(extra)std::iter_swap(distinct.begin()+3,it);
        distinct.resize(extra?4:3);
    }
    // Only a tie-break after score and all four tail guards, never a forced win.
    if(neutral)for(auto& r:distinct)
        if(r.values[0]==1. && r.values[4]==0 && r.values[5]==0)r.center=-1;
    return distinct;
}
// A common comparator must be measured, not selected from a previous run.
inline void includeReference(std::vector<CrossRow>& finals,const std::vector<CrossRow>& grid,double gain){
    for(const auto& row:grid){
        if(!row.eligible || row.values[0]!=gain || row.values[4]!=0 || row.values[5]!=0)continue;
        auto it=std::find_if(finals.begin(),finals.end(),[&](const auto& r){return r.values==row.values;});
        if(it==finals.end()){finals.push_back(row);it=finals.end()-1;}
        it->center=-1;
        return;
    }
}
// A single excursion still counts when it exceeds the next worst by more than slack.
inline double cappedPeak(std::array<double,6> v,double slack){
    std::sort(v.begin(),v.end());
    return std::max(v[4],v[5]-slack);
}
inline CrossRow selectCross(std::vector<CrossRow> rows,double& margin,bool keepRepeatLeader=false){
    const auto early=rows.empty()?0:rows.front().index;
    rows.erase(std::remove_if(rows.begin(),rows.end(),[](const auto& r){return !r.eligible;}),rows.end());
    if(rows.size()<2)throw std::runtime_error("镜像交叉有效组不足两组，未推荐");
    std::sort(rows.begin(),rows.end(),lowerCost);
    const auto& ref=rows.front();
    std::vector<double> noise;
    for(auto& r:rows)noise.push_back(r.spread);
    margin=std::min(.15*ref.cost,middle(noise));
    // Avoid a centering override when the first sweep and both-direction
    // medians already agree. Never promote a rejected or tied leader.
    if(keepRepeatLeader && ref.index==early && ref.cost<rows[1].cost)return ref;
    CrossRow pick=ref;
    for(const auto& x:rows){
        if(x.cost>ref.cost+margin || x.tail>ref.tail+1 || x.over>ref.over+1 ||
           x.fly>ref.fly+1 || x.wall>ref.wall+1)continue;
        if(x.center<pick.center)pick=x;
    }
    return pick;
}
}
