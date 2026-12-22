// Build with /utf-8 /std:c++17 /EHsc /I third_party\libjpeg-turbo\include ws2_32.lib
#include "../src/common/udp_socket.h"
#include "../src/sender/dxjp_batch.h"
#include "../src/sender/dxjp_vectors.h"
#include <cassert>
#include <cstdio>
#include <vector>

int main() {
    WSADATA data{};
    assert(!WSAStartup(MAKEWORD(2,2), &data));
    SOCKET rx=socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
    assert(rx!=INVALID_SOCKET);
    sockaddr_in local{};
    local.sin_family=AF_INET;
    local.sin_addr.s_addr=htonl(INADDR_LOOPBACK);
    auto addr=reinterpret_cast<sockaddr*>(&local);
    int bytes=sizeof(local);
    assert(!bind(rx,addr,bytes) && !getsockname(rx,addr,&bytes));
    const DWORD timeout=750;
    assert(!setsockopt(rx,SOL_SOCKET,SO_RCVTIMEO,
                       reinterpret_cast<const char*>(&timeout),sizeof(timeout)));
    {
        ether_stream::UdpSender tx;
        es::err::RateState log;
        const auto port=ntohs(local.sin_port);
        const auto other=static_cast<uint16_t>(port==65535 ? port-1 : port+1);
        assert(!tx.fixPeer("127.0.0.1",port));
        assert(tx.open("",0,nullptr,""));
        assert(!tx.fixPeer("127.0.0.1",0) && !tx.fixPeer("bad",port));
        assert(!tx.fixPeer("0.0.0.0",port) && !tx.fixPeer("224.0.0.1",port));
        assert(tx.fixPeer("127.0.0.1",port) && tx.fixPeer("127.0.0.1",port));
        assert(!tx.fixPeer("127.0.0.1",other));
        unsigned char header[48]={'D','X','J','P',0,1,0,48};
        unsigned char payload[1400]{};
        for(size_t i=0;i<sizeof(payload);++i) payload[i]=static_cast<unsigned char>(i*37);
        assert(!tx.sendTo("127.0.0.1",other,payload,17,log));
        assert(!tx.sendTo("127.0.0.2",port,payload,17,log));
        for (size_t n : {1u,1400u,517u}) {
            unsigned char out[1448]{};
            header[12]=static_cast<unsigned char>(n);
            assert(tx.sendTo("127.0.0.1",port,payload,n+48,log,header,48));
            assert(recv(rx,reinterpret_cast<char*>(out),sizeof(out),0)==int(n+48));
            assert(!std::memcmp(out,header,48) && !std::memcmp(out+48,payload,n));
        }
        auto checkPacket = [&](SOCKET receiver, uint16_t target) {
            unsigned char result[48]{};
            assert(tx.sendTo("127.0.0.1",target,header,sizeof(header),log));
            assert(recv(receiver,reinterpret_cast<char*>(result),sizeof(result),0)==48);
            assert(!std::memcmp(result,header,48));
        };
        checkPacket(rx,port);
        ether_stream::DxjpVectors series;
        std::vector<unsigned char> frame(1400*7+89, 0x65);
        auto packet=series.pack(header,frame.data(),frame.size(),0,1400,8);
        assert(packet.parts==8);
        bool rejected=true;
        auto sendParts=[&](DWORD count, size_t size) {
            return tx.sendVectors(series.parts.data(),count,size,rejected);
        };
        assert(!sendParts(16,packet.wire) && !rejected);
        if (tx.setSegmentationSize(1448)) {
            assert(!sendParts(15,packet.wire) && !rejected);
            assert(!sendParts(18,packet.wire) && !rejected);
            assert(!sendParts(16,packet.wire-1) && !rejected);
            if (sendParts(16,packet.wire)) {
                for (unsigned i=0;i<8;++i) {
                    unsigned char out[1448]{};
                    const int got=recv(rx,reinterpret_cast<char*>(out),sizeof(out),0);
                    assert(got==int(48+series.parts[2*i+1].len));
                    assert(!std::memcmp(out,series.parts[2*i].buf,48));
                    assert(!std::memcmp(out+48,series.parts[2*i+1].buf,got-48));
                }
            } else assert(rejected);
            assert(tx.setSegmentationSize(0));
            assert(!sendParts(16,packet.wire) && !rejected);
            checkPacket(rx,port);
        }
        SOCKET next=socket(AF_INET,SOCK_DGRAM,IPPROTO_UDP);
        assert(next!=INVALID_SOCKET);
        sockaddr_in second=local;
        second.sin_port=0;
        auto dest=reinterpret_cast<sockaddr*>(&second);
        int destSize=sizeof(second);
        assert(!bind(next,dest,destSize) && !getsockname(next,dest,&destSize));
        assert(!setsockopt(next,SOL_SOCKET,SO_RCVTIMEO,
                           reinterpret_cast<const char*>(&timeout),sizeof(timeout)));
        const auto nextPort=ntohs(second.sin_port);
        assert(nextPort!=port);
        tx.close();
        assert(tx.open("",0,nullptr,""));
        assert(!tx.fixPeer("bad",port));
        checkPacket(next,nextPort);
        checkPacket(rx,port);
        assert(tx.fixPeer("127.0.0.1",nextPort));
        checkPacket(next,nextPort);
        closesocket(next);
    }
    bool supported=true;
    for (size_t chunk : {1200u,1400u}) {
        ether_stream::UdpSender sender;
        assert(sender.open("",0,nullptr,""));
        es::err::RateState rate;
        ether_stream::DxjpBatch packet;
        unsigned char header[48]={'D','X','J','P',0,1,0,48};
        std::vector<unsigned char> input(chunk*17+42);
        for(size_t i=0;i<input.size();++i) input[i]=static_cast<unsigned char>(i*67);
        const auto segment=sizeof(header)+chunk;
        bool active=sender.setSegmentationSize(static_cast<DWORD>(segment));
        const auto send=[&](unsigned char* p,size_t n,bool* unsupported=nullptr){
            return sender.sendTo("127.0.0.1",ntohs(local.sin_port),p,n,rate,nullptr,0,unsupported);
        };
        size_t offset=0;
        while(offset<input.size()){
            auto b=packet.pack(header,input.data(),input.size(),offset,chunk);
            assert(b.parts);
            if(active) {
                bool rejected=false;
                if(!send(packet.data.data(),b.wire,&rejected)) {
                    assert(rejected);
                    sender.setSegmentationSize(0);
                    active=false;
                }
            }
            for(size_t i=0;i<b.wire;i+=segment) {
                auto p=packet.data.data()+i;
                auto n=(std::min)(segment,b.wire-i);
                if(!active) assert(send(p,n));
                char received[1448];
                int got=recv(rx,received,sizeof(received),0);
                assert(got==static_cast<int>(n) && !std::memcmp(p,received,n));
            }
            offset+=b.payload;
        }
        std::printf("payload=%zu segmented=%d received 18 intact datagrams\n",chunk,active);
        supported&=active;
    }
    closesocket(rx);
    WSACleanup();
    return supported?0:77;
}
