#include <algorithm>
#include <random>
#include <cstdio>
#include <vector>
#include <windows.h>
#include "../src/sender/ndi_uyvy.h"

int main() {
    if (!IsProcessorFeaturePresent(PF_AVX2_INSTRUCTIONS_AVAILABLE)) return 2;
    std::mt19937 gen(82);
    int tests=0;
    for (int w: {16,32,112,320,576}) for(int h: {2,6,320}) for(int pad: {0,17}) {
        const int pitch=4*w+pad;
        std::vector<uint8_t> input(pitch*h+1);
        for(auto& v:input)v=static_cast<uint8_t>(gen());
        for(int mode: {1,2}) {
            std::vector<uint8_t> out(2*w*h+2,13);
            auto convert=mode==2?ether_stream::packNdiUyvy<true>:ether_stream::packNdiUyvy<false>;
            convert(input.data()+1,pitch,out.data()+1,w,h);
            if(out.front()!=13 || out.back()!=13)return 1;
            for(int y=0;y<h;y+=2)for(int x=0;x<w;x+=2){
                int Y[4],U[2],V[2],sum=0;
                for(int i=0;i<2;i++){
                    const auto* p=input.data()+1+(y+i)*pitch+x*4;
                    int b=p[0]+p[4],g=p[1]+p[5],r=p[2]+p[6];
                    U[i]=(112*b-74*g-38*r+65792)/512;
                    V[i]=(-18*b-94*g+112*r+65792)/512;
                    for(int j=0;j<2;j++,p+=4){
                        Y[i*2+j]=(25*p[0]+129*p[1]+66*p[2]+128)/256+16;
                        sum+=Y[i*2+j];
                    }
                }
                for(int i=0;i<4;i++){
                    const auto* p=out.data()+1+2*((y+i/2)*w+x+i%2);
                    const int luma=mode==1?Y[i]:(std::clamp)((sum+2)/4,Y[i]-8,Y[i]+8);
                    if (p[0]!=(i%2?V[i/2]:U[i/2]) || p[1]!=luma)return 1;
                }
            }
            tests++;
        }
    }
    std::printf("%d cases passed\n",tests);
}
