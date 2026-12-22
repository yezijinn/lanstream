#define _CRT_SECURE_NO_WARNINGS
#include "../src/sender/jpeg_bands.h"
#include <vector>
#include <cstdio>
#include <cassert>
#include <algorithm>
#include <cstring>
#ifdef NDEBUG
#error assertions required
#endif
static long long nowTicks(){LARGE_INTEGER v; assert(QueryPerformanceCounter(&v));return v.QuadPart;}
static unsigned long long processTime(){
 FILETIME c,e,k,u;
 assert(GetProcessTimes(GetCurrentProcess(),&c,&e,&k,&u));
 auto ticks=[](FILETIME f){return (static_cast<unsigned long long>(f.dwHighDateTime)<<32)+f.dwLowDateTime;};
 return ticks(k)+ticks(u);
}
int main(int argc,char** argv){
 assert(argc==2);
 auto f=fopen(argv[1],"rb");assert(f);
 const size_t stride=409600;
 std::vector<unsigned char> data(1889*stride);
 assert(fread(data.data(),stride,1889,f)==1889 && fgetc(f)==EOF && !ferror(f));
 fclose(f);
 LARGE_INTEGER freq;assert(QueryPerformanceFrequency(&freq));
 auto cap=tjBufSize(320,320,TJSAMP_420);
 std::vector<unsigned char> a(cap),b(cap);
 auto enc=tjInitCompress(),single=tjInitCompress();assert(enc && single);
 assert(!tj3Set(enc,TJPARAM_RESTARTROWS,10)); assert(!tj3Set(single,TJPARAM_RESTARTROWS,10));
 {
 ether_stream::JpegBands bands;
 bands.configure(true,nullptr);
 auto run=[&](bool parallel,size_t i){
  auto src=data.data()+i*stride;
  unsigned long len=cap;
  if(parallel){
   assert(bands.run(enc,a.data(),cap,src,320,1280,320,88,TJSAMP_420,len));
  }else{
   auto dst=b.data();
   assert(!tjCompress2(single,src,320,1280,320,TJPF_BGRA,&dst,&len,TJSAMP_420,88,TJFLAG_FASTDCT|TJFLAG_NOREALLOC));
  }
  return len;
 };
 for(size_t i=0;i<1889;++i){
  auto n=run(true,i);assert(n==run(false,i) && !std::memcmp(a.data(),b.data(),n));
 }
 for(bool par:{true,false,false,true,false,true,true,false}){
  std::vector<long long> us;us.reserve(1889);
  for(int i=0;i<32;++i)run(par,i);
  ULONG64 begin=0,end=0;assert(QueryProcessCycleTime(GetCurrentProcess(),&begin));auto start=processTime();
  for(int i=0;i<1889;++i){
   auto t=nowTicks();run(par,i);us.push_back(nowTicks()-t);
  }
  auto cpu=processTime()-start;assert(QueryProcessCycleTime(GetCurrentProcess(),&end));
  std::sort(us.begin(),us.end());
  printf("%s,%.2f,%.2f,%.2f,%.2f\n",par?"parallel":"single",cpu/18890.,us[944]*1e6/freq.QuadPart,us[1794]*1e6/freq.QuadPart,(end-begin)/1889.0);
 }
 }
 tjDestroy(enc);tjDestroy(single);
}
