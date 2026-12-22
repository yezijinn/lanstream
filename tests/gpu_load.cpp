// Independent, bounded synthetic workload for presentation experiments.
// Standard mode preserves the original 12 dispatches and three Flush calls.
// Only the load process and the synthetic presenter ever insert GPU queries.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <thread>
#include <vector>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cmath>
using Microsoft::WRL::ComPtr;
using u64=uint64_t;
static u64 now(){LARGE_INTEGER t;QueryPerformanceCounter(&t);return t.QuadPart;}
static u64 qpc(){return now();}
#include "gpu_interval.h"
static LARGE_INTEGER hz;
static double ms(u64 n){return n*1000./hz.QuadPart;}
static std::atomic_bool done;
static std::atomic_uint64_t work;
void cpu(int seed){
 std::vector<unsigned> v(24*1024*1024,seed+1);
 unsigned h=seed+1, mask=16*1024*1024-1;
 size_t idx=0;
 while(!done){
  // Blend streamed data with random cache misses, in bounded slices.
  for(unsigned n=0;n<4096;++n){
   unsigned x=v[idx];h=(x^h)*1664525u+1013904223u;
   v[idx++]=(x+(h>>6))^v[h&mask];if(idx==v.size())idx=0;
  }
  work.fetch_add(4096,std::memory_order_relaxed);
 }
}
#define CHECK(x) if(FAILED(x)){printf("failed %d\n",__LINE__);ExitProcess(2);}
int main(int argc,char**argv){
 if(argc!=4 && argc!=5)return 2;
 // Optional experiment only: cover identical pixels in half-height strips.
 // Keep the same number of explicit command-buffer flushes per frame.
 const bool halves=(argc==5 && strcmp(argv[4],"half")==0);
 if(argc==5 && !halves)return 2;
 int seconds=std::clamp(atoi(argv[1]),1,120), ncpu=std::clamp(atoi(argv[2]),0,8), loops=std::clamp(atoi(argv[3]),1,32);
 QueryPerformanceFrequency(&hz);
 ComPtr<ID3D11Device> dev;ComPtr<ID3D11DeviceContext> ctx;
 CHECK(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&dev,nullptr,&ctx))
 ComPtr<ID3D11Device5> d;ComPtr<ID3D11DeviceContext4> c;CHECK(dev.As(&d)) CHECK(ctx.As(&c))
 ComPtr<ID3D11Fence> fence;CHECK(d->CreateFence(0,D3D11_FENCE_FLAG_NONE,IID_PPV_ARGS(&fence)))
 HANDLE ev=CreateEventW(nullptr,FALSE,FALSE,nullptr);
 const char* shader=R"(RWTexture2D<float4> outPix : register(u0);
 [numthreads(16,16,1)]void main(uint3 p:SV_DispatchThreadID){
 #ifdef LOWER
 p.y+=544;
 #endif
 float4 v=frac((p.x*0.0021+p.y*0.0013)*float4(1.61,1.71,1.92,2.81));
 [unroll]for(int i=0;i<60;i++){v=frac(v.wzyx*1.613+v.yxwz*v.xzyw+0.34);}
 outPix[p.xy]=v;})";
 ComPtr<ID3DBlob> code,err; CHECK(D3DCompile(shader,strlen(shader),nullptr,nullptr,nullptr,"main","cs_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&err))
 ComPtr<ID3D11ComputeShader> cs;CHECK(d->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&cs))
 ComPtr<ID3D11ComputeShader> lower;
 if(halves) {
  const D3D_SHADER_MACRO macros[]={{"LOWER","1"},{nullptr,nullptr}};
  code.Reset();err.Reset();
  CHECK(D3DCompile(shader,strlen(shader),nullptr,macros,nullptr,"main","cs_5_0",D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&err))
  CHECK(d->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&lower))
 }
 D3D11_TEXTURE2D_DESC desc{};desc.Width=1920;desc.Height=1088;desc.MipLevels=desc.ArraySize=1;desc.Format=DXGI_FORMAT_R16G16B16A16_FLOAT;desc.SampleDesc.Count=1;desc.BindFlags=D3D11_BIND_UNORDERED_ACCESS;
 ComPtr<ID3D11Texture2D> tex;ComPtr<ID3D11UnorderedAccessView> view;
 CHECK(d->CreateTexture2D(&desc,nullptr,&tex)) CHECK(d->CreateUnorderedAccessView(tex.Get(),nullptr,&view))
 c->CSSetShader(cs.Get(),nullptr,0);c->CSSetUnorderedAccessViews(0,1,view.GetAddressOf(),nullptr);
 const bool stamp=GetEnvironmentVariableW(L"LANSTREAM_TEST_LOAD_TIME",nullptr,0)!=0;
 GpuInterval interval;
 if(stamp) {
  ComPtr<IDXGIDevice> dx;
  ComPtr<IDXGIAdapter> adapter;
  CHECK(dev.As(&dx))
  CHECK(dx->GetAdapter(&adapter))
  if(loops>12 || (halves && seconds>64))return 4;
  if(!interval.open(adapter.Get(),dev.Get(),ctx.Get(),262144))return 4;
 }
 unsigned sequence=0;
 std::vector<std::thread> threads;
 for(int i=0;i<ncpu;i++)threads.emplace_back(cpu,i);
 HANDLE timer=CreateWaitableTimerExW(nullptr,nullptr,CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,TIMER_ALL_ACCESS);
 u64 start=now(),index=0;double next=0;bool ok=true;
 printf("qpc_us,frame,render_ms,steps\n");fflush(stdout);
 while(ms(now()-start)<1000.*seconds && !(GetAsyncKeyState(VK_F1)&32768) && GetFileAttributesW(L"endload108.flag")==INVALID_FILE_ATTRIBUTES){
  auto a=now();
  for(int j=0;j<loops*(halves?2:1);j++){
   if(halves)c->CSSetShader((j%2?lower:cs).Get(),nullptr,0);
   if(stamp) interval.begin();
   c->Dispatch(120,halves?34:68,1);
   if(stamp)interval.end();
   if((j+1)%(halves?8:4)==0)c->Flush();
   if(stamp)interval.record(++sequence);
  }
  if(FAILED(c->Signal(fence.Get(),++index)) || FAILED(fence->SetEventOnCompletion(index,ev))){ok=false;break;}
  c->Flush();if(WaitForSingleObject(ev,500)!=WAIT_OBJECT_0){ok=false;break;}
  auto b=now();
  printf("%llu,%llu,%.4lf,%llu\n",a*1000000ULL/hz.QuadPart,index,ms(b-a),work.load());
  if(index%165==0)fflush(stdout);
  next+=1000./165;
  double gap=next-ms(b-start);
  if(gap>0){LARGE_INTEGER t;t.QuadPart=-static_cast<LONGLONG>(gap*10000+1);SetWaitableTimer(timer,&t,0,nullptr,nullptr,FALSE);WaitForSingleObject(timer,12);}
  else if(gap< -6)next=ms(b-start);
 }
 done=true;for(auto&t:threads)t.join();CloseHandle(timer);CloseHandle(ev);
 if(ok && stamp && !interval.close())return 4;
 return ok?0:2;
}
