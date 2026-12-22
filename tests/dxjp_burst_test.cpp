#include "../src/common/udp_socket.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <vector>
#include <cstring>
int main(){
    WSADATA w{};
    assert(!WSAStartup(MAKEWORD(2,2),&w));
    SOCKET r=socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
    assert(r!=INVALID_SOCKET);
    sockaddr_in a{};
    a.sin_family=AF_INET;
    a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    auto b=reinterpret_cast<sockaddr*>(&a);
    int len=sizeof(a);
    assert(!bind(r,b,len) && !getsockname(r,b,&len));
    const auto port=ntohs(a.sin_port);
    const DWORD timeout=2300, buf=2*1024*1024;
    assert(!setsockopt(r,SOL_SOCKET,SO_RCVTIMEO,reinterpret_cast<const char*>(&timeout),sizeof(timeout)));
    assert(!setsockopt(r,SOL_SOCKET,SO_RCVBUF,reinterpret_cast<const char*>(&buf),sizeof(buf)));
    const std::string ip="127.0.0.1";
    using clock=std::chrono::steady_clock;
    using byte=unsigned char;
    std::array<byte,48> head={'D','X','J','P',0,1,0,48};
    std::array<byte,1448> tmp{},received{};
    std::vector<byte> source(60000);
    for(size_t i=0;i<source.size();++i) source[i]=byte((i*103u+i/17u)%256u);
    auto tx=source;
    ether_stream::UdpSender plain, connected;
    assert(plain.open("",0,nullptr,"") && connected.open("",0,nullptr,""));
    assert(connected.fixPeer(ip,port));
    es::err::RateState rate;
    for(int trial=0;trial<12;trial++){
        for(int pos=0;pos<6;pos++){
            const int k=trial%2 ? (trial+6-pos)%6 : (trial+pos)%6;
            const int mode=k%3;
            auto &s=k/3 ? connected : plain;
            std::vector<double> ticks, us;
            for(int step=0;step<240;step++){
                const size_t n=15000+step%23*905;
                constexpr size_t chunk=1400;
                std::copy_n(source.data(),n,tx.data());
                ULONG64 before=0,after=0;
                assert(QueryThreadCycleTime(GetCurrentThread(),&before));
                auto start=clock::now();
                for(size_t i=0;i<n;i+=chunk){
                    const size_t l=(std::min)(n-i,chunk);
                    head[15]=byte(i/chunk);
                    auto ptr=tx.data()+i;
                    auto h=head.data();
                    if(mode==1 && i>=head.size()){
                        ptr-=head.size();
                        std::memcpy(ptr,h,head.size());h=nullptr;
                    } else if(mode==2){
                        std::memcpy(tmp.data(),h,head.size());
                        std::memcpy(tmp.data()+head.size(),ptr,l);
                        ptr=tmp.data();h=nullptr;
                    }
                    assert(s.sendTo(ip,port,ptr,l+head.size(),rate,h,head.size()));
                }
                const auto ns=std::chrono::duration_cast<std::chrono::nanoseconds>(clock::now()-start);
                assert(QueryThreadCycleTime(GetCurrentThread(),&after));
                if(step>=10){
                    ticks.push_back(double(after-before));
                    us.push_back(double(ns.count())/1000.);
                }
                for(size_t i=0;i<n;i+=chunk){
                    const size_t l=(std::min)(n-i,chunk);
                    const int got=recv(r,reinterpret_cast<char*>(received.data()),int(received.size()),0);
                    assert(got==int(l+head.size()));
                    head[15]=byte(i/chunk);
                    assert(!std::memcmp(received.data(),head.data(),head.size()));
                    assert(!std::memcmp(received.data()+head.size(),source.data()+i,l));
                }
            }
            std::sort(ticks.begin(),ticks.end());std::sort(us.begin(),us.end());
            std::printf("M,%d,%d,%.0f,%.0f,%.3f,%.3f\n",trial,k,ticks[114],ticks[218],us[114],us[218]);
        }
    }
    plain.close();connected.close();closesocket(r);WSACleanup();
}