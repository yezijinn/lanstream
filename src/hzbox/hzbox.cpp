#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <d2d1.h>
#include <wincodec.h>
#include <shobjidl.h>
#include <wrl/client.h>
#include <mmsystem.h>
#include <pdh.h>
#include <pdhmsg.h>
#include <vector>
#include <map>
#include <mutex>
#include <algorithm>
#include <cwchar>
#include <atomic>
#include <chrono>
#include <thread>
#include <cmath>
#include <string>
#pragma comment(lib,"d2d1.lib")
#pragma comment(lib,"windowscodecs.lib")
#pragma comment(lib,"winmm.lib")
#pragma comment(lib,"pdh.lib")
#pragma comment(lib,"ole32.lib")

static HWND windowHandle, editHandle, labelHandle, infoHandle;
static ID2D1Factory* factory=nullptr;
static ID2D1HwndRenderTarget* target=nullptr;
static IWICImagingFactory* wic=nullptr;
static ID2D1Bitmap* images[18]{};
static Microsoft::WRL::ComPtr<IWICBitmap> customImage;
static Microsoft::WRL::ComPtr<ID2D1Bitmap> customBitmap;
static std::atomic<bool> running{true};
static std::atomic<int> fps{60};
static std::thread ticker, monitorThread;
static std::mutex infoMutex;
static std::wstring infoText;
static HBRUSH editBrush;
static HFONT font, editFont;
static ULONGLONG started;
static void releaseImages(){ customBitmap.Reset(); for(auto &p:images){if(p){p->Release();p=nullptr;}} if(target){target->Release();target=nullptr;} }
static bool createTarget(){
 if(target) return true;
 RECT r{}; GetClientRect(windowHandle,&r);
 if(FAILED(factory->CreateHwndRenderTarget(D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT, D2D1::PixelFormat(), 96.0f, 96.0f),D2D1::HwndRenderTargetProperties(windowHandle,D2D1::SizeU(r.right,r.bottom)),&target))) return false;
 for(int i=0;i<18;i++){
  HRSRC res=FindResourceW(nullptr,MAKEINTRESOURCEW(101+i),MAKEINTRESOURCEW(10)); if(!res) return false;
  HGLOBAL data=LoadResource(nullptr,res); DWORD size=SizeofResource(nullptr,res); void* bytes=LockResource(data);
  IWICStream* stream=nullptr; IWICBitmapDecoder* decoder=nullptr; IWICBitmapFrameDecode* frame=nullptr; IWICFormatConverter* converter=nullptr;
  HRESULT hr=wic->CreateStream(&stream);
  if(SUCCEEDED(hr)) hr=stream->InitializeFromMemory(static_cast<BYTE*>(bytes),size);
  if(SUCCEEDED(hr)) hr=wic->CreateDecoderFromStream(stream,nullptr,WICDecodeMetadataCacheOnLoad,&decoder);
  if(SUCCEEDED(hr)) hr=decoder->GetFrame(0,&frame);
  if(SUCCEEDED(hr)) hr=wic->CreateFormatConverter(&converter);
  if(SUCCEEDED(hr)) hr=converter->Initialize(frame,GUID_WICPixelFormat32bppPBGRA,WICBitmapDitherTypeNone,nullptr,0,WICBitmapPaletteTypeCustom);
  if(SUCCEEDED(hr)) hr=target->CreateBitmapFromWicBitmap(converter,nullptr,&images[i]);
  if(converter) converter->Release(); if(frame) frame->Release(); if(decoder) decoder->Release(); if(stream) stream->Release();
  if(FAILED(hr)) {releaseImages(); return false;}
 }
 if(customImage && FAILED(target->CreateBitmapFromWicBitmap(customImage.Get(),nullptr,customBitmap.ReleaseAndGetAddressOf()))){releaseImages(); return false;}
 return true;
}

static HRESULT loadCustomImage(const wchar_t* path) {
 using Microsoft::WRL::ComPtr;
 ComPtr<IWICBitmapDecoder> decoder;
 ComPtr<IWICBitmapFrameDecode> frame;
 ComPtr<IWICBitmapClipper> clipper;
 ComPtr<IWICFormatConverter> converter;
 ComPtr<IWICBitmap> image;
 ComPtr<ID2D1Bitmap> bitmap;
 HRESULT hr=wic->CreateDecoderFromFilename(path,nullptr,GENERIC_READ,WICDecodeMetadataCacheOnLoad,&decoder);
 if(SUCCEEDED(hr)) hr=decoder->GetFrame(0,&frame);
 UINT width=0,height=0;
 if(SUCCEEDED(hr)) hr=frame->GetSize(&width,&height);
 if(SUCCEEDED(hr) && (!width || !height)) hr=WINCODEC_ERR_BADIMAGE;
 WICRect region{static_cast<INT>((width>640 ? width-640 : 0)/2),static_cast<INT>((height>640 ? height-640 : 0)/2),static_cast<INT>(std::min(width,640u)),static_cast<INT>(std::min(height,640u))};
 if(SUCCEEDED(hr)) hr=wic->CreateBitmapClipper(&clipper);
 if(SUCCEEDED(hr)) hr=clipper->Initialize(frame.Get(),&region);
 if(SUCCEEDED(hr)) hr=wic->CreateFormatConverter(&converter);
 if(SUCCEEDED(hr)) hr=converter->Initialize(clipper.Get(),GUID_WICPixelFormat32bppPBGRA,WICBitmapDitherTypeNone,nullptr,0,WICBitmapPaletteTypeCustom);
 if(SUCCEEDED(hr)) hr=wic->CreateBitmapFromSource(converter.Get(),WICBitmapCacheOnLoad,&image);
 if(SUCCEEDED(hr)) hr=image->SetResolution(96,96);
 if(SUCCEEDED(hr) && !createTarget()) hr=E_FAIL;
 if(SUCCEEDED(hr)) hr=target->CreateBitmapFromWicBitmap(image.Get(),nullptr,&bitmap);
 if(SUCCEEDED(hr)){customImage=image; customBitmap=bitmap; InvalidateRect(windowHandle,nullptr,FALSE);}
 return hr;
}

static void chooseCustomImage(HWND owner) {
 using Microsoft::WRL::ComPtr;
 ComPtr<IFileOpenDialog> dialog;
 HRESULT hr=CoCreateInstance(CLSID_FileOpenDialog,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&dialog));
 if(SUCCEEDED(hr)) {
  const COMDLG_FILTERSPEC filters[]={{L"图片文件",L"*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.tif;*.tiff"},{L"所有文件",L"*.*"}};
  hr=dialog->SetFileTypes(ARRAYSIZE(filters),filters);
  if(SUCCEEDED(hr)) hr=dialog->SetTitle(L"选择 HzBox 图片");
  if(SUCCEEDED(hr)) hr=dialog->Show(owner);
 }
 if(hr==HRESULT_FROM_WIN32(ERROR_CANCELLED)) return;
 ComPtr<IShellItem> item;
 PWSTR path=nullptr;
 if(SUCCEEDED(hr)) hr=dialog->GetResult(&item);
 if(SUCCEEDED(hr)) hr=item->GetDisplayName(SIGDN_FILESYSPATH,&path);
 if(SUCCEEDED(hr)) hr=loadCustomImage(path);
 if(path) CoTaskMemFree(path);
 if(FAILED(hr)){
  wchar_t message[512]{};
  swprintf_s(message,L"无法打开或解码图片。请确认文件存在、可读取且为受支持的图片格式。\n\n系统错误码：0x%08lX",static_cast<unsigned long>(hr));
  MessageBoxW(owner,message,L"选择图片失败",MB_OK|MB_ICONERROR);
 }
}
static void paint(){
 PAINTSTRUCT ps; BeginPaint(windowHandle,&ps);
 if(createTarget()){
  target->BeginDraw(); target->Clear(D2D1::ColorF(0x20252d));
  ID2D1SolidColorBrush* brush=nullptr;
  if(SUCCEEDED(target->CreateSolidColorBrush(D2D1::ColorF(0x080a0d),&brush))){target->FillRectangle(D2D1::RectF(40,40,680,680),brush);brush->Release();}
  int index=static_cast<int>(((GetTickCount64()-started)/2000)%18);
  ID2D1Bitmap* image=customImage ? customBitmap.Get() : images[index];
  D2D1_SIZE_F s=image->GetSize(); float x=40+std::floor((640-s.width)/2), y=40+std::floor((640-s.height)/2);
  target->DrawBitmap(image,D2D1::RectF(x,y,x+s.width,y+s.height),1.0f,D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
  if(target->EndDraw()==D2DERR_RECREATE_TARGET) releaseImages();
 }
 EndPaint(windowHandle,&ps);
}
static unsigned long long fileTicks(FILETIME t){ return (static_cast<unsigned long long>(t.dwHighDateTime)<<32)|t.dwLowDateTime; }
static void monitorPerformance(){
 PDH_HQUERY query=nullptr; PDH_HCOUNTER counter=nullptr;
 bool gpuAvailable=PdhOpenQueryW(nullptr,0,&query)==ERROR_SUCCESS;
 if(gpuAvailable && PdhAddEnglishCounterW(query,L"\\GPU Engine(*)\\Utilization Percentage",0,&counter)!=ERROR_SUCCESS) gpuAvailable=false;
 if(gpuAvailable) PdhCollectQueryData(query);
 FILETIME idle{},kernel{},user{}; GetSystemTimes(&idle,&kernel,&user);
 auto lastIdle=fileTicks(idle), lastKernel=fileTicks(kernel), lastUser=fileTicks(user);
 while(running){
  for(int i=0;i<10 && running;i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
  if(!running) break;
  int cpu=-1,ram=-1,gpu=-1;
  if(GetSystemTimes(&idle,&kernel,&user)){
   auto di=fileTicks(idle)-lastIdle, dk=fileTicks(kernel)-lastKernel, du=fileTicks(user)-lastUser;
   if(dk+du) cpu=static_cast<int>(std::lround(100.0*(dk+du-di)/(dk+du)));
   lastIdle=fileTicks(idle); lastKernel=fileTicks(kernel); lastUser=fileTicks(user);
  }
  MEMORYSTATUSEX mem{}; mem.dwLength=sizeof(mem); if(GlobalMemoryStatusEx(&mem)) ram=static_cast<int>(mem.dwMemoryLoad);
  if(gpuAvailable && PdhCollectQueryData(query)==ERROR_SUCCESS){
   DWORD bytes=0,count=0; PDH_STATUS status=PdhGetFormattedCounterArrayW(counter,PDH_FMT_DOUBLE,&bytes,&count,nullptr);
   if(status==PDH_MORE_DATA && bytes){
    std::vector<unsigned char> buffer(bytes); auto items=reinterpret_cast<PDH_FMT_COUNTERVALUE_ITEM_W*>(buffer.data());
    if(PdhGetFormattedCounterArrayW(counter,PDH_FMT_DOUBLE,&bytes,&count,items)==ERROR_SUCCESS){
     std::map<std::wstring,double> engines;
     for(DWORD i=0;i<count;i++) if(items[i].FmtValue.CStatus==ERROR_SUCCESS || items[i].FmtValue.CStatus==PDH_CSTATUS_NEW_DATA){
      std::wstring name=items[i].szName; auto start=name.find(L"luid_"); if(start!=std::wstring::npos) engines[name.substr(start)]+=std::max(0.0,items[i].FmtValue.doubleValue);
     }
     if(!engines.empty()){double peak=0; for(const auto& item:engines) peak=std::max(peak,item.second); gpu=static_cast<int>(std::lround(std::min(100.0,peak)));}
    }
   } else if(status==ERROR_SUCCESS && count==0) gpu=0;
  }
  MONITORINFOEXW mi{}; mi.cbSize=sizeof(mi); DEVMODEW dm{}; dm.dmSize=sizeof(dm);
  bool display=GetMonitorInfoW(MonitorFromWindow(windowHandle,MONITOR_DEFAULTTONEAREST),&mi) && EnumDisplaySettingsW(mi.szDevice,ENUM_CURRENT_SETTINGS,&dm);
  auto percent=[](int value){return value<0 ? std::wstring(L"--") : std::to_wstring(value)+L"%";};
  std::wstring text=display ? std::to_wstring(dm.dmPelsWidth)+L" × "+std::to_wstring(dm.dmPelsHeight)+L"   "+std::to_wstring(dm.dmDisplayFrequency)+L" Hz" : L"显示器 --";
  text+=L"     CPU "+percent(cpu)+L"     GPU "+percent(gpu)+L"     内存 "+percent(ram);
  {std::lock_guard<std::mutex> lock(infoMutex); infoText=std::move(text);}
  PostMessageW(windowHandle,WM_APP+1,0,0);
 }
 if(query) PdhCloseQuery(query);
}
static LRESULT CALLBACK proc(HWND h,UINT m,WPARAM w,LPARAM l){
 switch(m){
 case WM_PAINT: paint(); return 0;
 case WM_APP+1: {std::lock_guard<std::mutex> lock(infoMutex); SetWindowTextW(infoHandle,infoText.c_str()); return 0;}
 case WM_ERASEBKGND: return 1;
 case WM_NCHITTEST: {LRESULT hit=DefWindowProcW(h,m,w,l); if(hit==HTCLIENT){POINT p{GET_X_LPARAM(l),GET_Y_LPARAM(l)}; ScreenToClient(h,&p); if(p.y<40 && p.x<300) return HTCAPTION;} return hit;}
 case WM_CTLCOLORSTATIC: case WM_CTLCOLOREDIT: SetTextColor((HDC)w,RGB(230,235,240)); SetBkColor((HDC)w,RGB(32,37,45)); return (LRESULT)editBrush;
 case WM_DRAWITEM: {
  auto d=reinterpret_cast<DRAWITEMSTRUCT*>(l); HBRUSH b=CreateSolidBrush((d->itemState & ODS_SELECTED) ? RGB(62,105,150) : RGB(48,58,70)); FillRect(d->hDC,&d->rcItem,b); DeleteObject(b); SetBkMode(d->hDC,TRANSPARENT); SetTextColor(d->hDC,RGB(235,240,245)); SelectObject(d->hDC,font); wchar_t text[32]{}; GetWindowTextW(d->hwndItem,text,32); DrawTextW(d->hDC,text,-1,&d->rcItem,DT_CENTER|DT_VCENTER|DT_SINGLELINE); return TRUE;
 }
 case WM_COMMAND:
  if(LOWORD(w)==2){wchar_t str[32]{}; GetWindowTextW(editHandle,str,32); wchar_t* end=nullptr; long v=wcstol(str,&end,10); if(end!=str && *end==0 && v>=1 && v<=1000){fps.store((int)v); SetWindowTextW(labelHandle,L"HzBox   刷新率 (Hz)");} else {SetWindowTextW(labelHandle,L"请输入 1–1000 Hz"); SetFocus(editHandle);} return 0;}
  if(LOWORD(w)==3){DestroyWindow(h);return 0;}
  if(LOWORD(w)==4){chooseCustomImage(h);return 0;} break;
 case WM_DESTROY: running=false; PostQuitMessage(0); return 0;
 }
 return DefWindowProcW(h,m,w,l);
}
int runHzBox(HINSTANCE inst){
 SetProcessDPIAware(); CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
 if(FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED,&factory)) || FAILED(CoCreateInstance(CLSID_WICImagingFactory,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&wic)))){MessageBoxW(nullptr,L"图形组件初始化失败，请检查 Windows 系统。",L"HzBox",MB_ICONERROR);return 1;}
 POINT pt{GetSystemMetrics(SM_CXSCREEN)/2,GetSystemMetrics(SM_CYSCREEN)/2}; MONITORINFOEXW mi{}; mi.cbSize=sizeof(mi); GetMonitorInfoW(MonitorFromPoint(pt,MONITOR_DEFAULTTOPRIMARY),&mi);
 DEVMODEW dm{}; dm.dmSize=sizeof(dm); if(EnumDisplaySettingsW(mi.szDevice,ENUM_CURRENT_SETTINGS,&dm) && dm.dmDisplayFrequency>1) fps=(int)dm.dmDisplayFrequency;
 editBrush=CreateSolidBrush(RGB(32,37,45)); font=CreateFontW(17,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Microsoft YaHei UI");
 editFont=CreateFontW(20,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,0,0,CLEARTYPE_QUALITY,0,L"Microsoft YaHei UI");
 WNDCLASSW wc{}; wc.lpfnWndProc=proc; wc.hInstance=inst; wc.lpszClassName=L"HzBoxWindow"; wc.hCursor=LoadCursor(nullptr,IDC_ARROW); wc.hbrBackground=editBrush; RegisterClassW(&wc);
 int x=mi.rcMonitor.left+(mi.rcMonitor.right-mi.rcMonitor.left-720)/2; int y=mi.rcMonitor.top+(mi.rcMonitor.bottom-mi.rcMonitor.top-720)/2;
 windowHandle=CreateWindowExW(WS_EX_TOPMOST,L"HzBoxWindow",L"HzBox",WS_POPUP|WS_CLIPCHILDREN,x,y,720,720,nullptr,nullptr,inst,nullptr);
 if(!windowHandle){MessageBoxW(nullptr,L"窗口创建失败，请重新运行。",L"HzBox",MB_ICONERROR);return 1;}
 labelHandle=CreateWindowW(L"STATIC",L"HzBox   刷新率 (Hz)",WS_CHILD|WS_VISIBLE,14,9,180,24,windowHandle,nullptr,inst,nullptr);
 editHandle=CreateWindowExW(0,L"EDIT",std::to_wstring(fps.load()).c_str(),WS_CHILD|WS_VISIBLE|WS_BORDER|ES_NUMBER|ES_CENTER|ES_MULTILINE,200,6,75,27,windowHandle,(HMENU)1,inst,nullptr);
 auto apply=CreateWindowW(L"BUTTON",L"应用",WS_CHILD|WS_VISIBLE|BS_OWNERDRAW,285,5,65,29,windowHandle,(HMENU)2,inst,nullptr);
 auto choose=CreateWindowW(L"BUTTON",L"用户自行上传图片",WS_CHILD|WS_VISIBLE|BS_OWNERDRAW,365,5,155,29,windowHandle,(HMENU)4,inst,nullptr);
 infoHandle=CreateWindowW(L"STATIC",L"正在读取电脑性能…",WS_CHILD|WS_VISIBLE|SS_CENTER,40,689,640,25,windowHandle,nullptr,inst,nullptr);
 auto close=CreateWindowW(L"BUTTON",L"关闭",WS_CHILD|WS_VISIBLE|BS_OWNERDRAW,641,5,65,29,windowHandle,(HMENU)3,inst,nullptr);
 SendMessageW(labelHandle,WM_SETFONT,(WPARAM)font,TRUE); SendMessageW(editHandle,WM_SETFONT,(WPARAM)editFont,TRUE); SendMessageW(apply,WM_SETFONT,(WPARAM)font,TRUE); SendMessageW(choose,WM_SETFONT,(WPARAM)font,TRUE); SendMessageW(close,WM_SETFONT,(WPARAM)font,TRUE); SendMessageW(infoHandle,WM_SETFONT,(WPARAM)font,TRUE);
 RECT editClient{}; GetClientRect(editHandle,&editClient);
 HDC editDC=GetDC(editHandle); HFONT oldFont=static_cast<HFONT>(SelectObject(editDC,editFont));
 TEXTMETRICW metrics{}; GetTextMetricsW(editDC,&metrics); SelectObject(editDC,oldFont); ReleaseDC(editHandle,editDC);
 editClient.top=std::max<LONG>(0,(editClient.bottom-metrics.tmHeight)/2); editClient.bottom=editClient.top+metrics.tmHeight;
 SendMessageW(editHandle,EM_SETRECTNP,0,reinterpret_cast<LPARAM>(&editClient));
 started=GetTickCount64(); ShowWindow(windowHandle,SW_SHOW); UpdateWindow(windowHandle);
 monitorThread=std::thread(monitorPerformance);
 timeBeginPeriod(1); ticker=std::thread([]{auto next=std::chrono::steady_clock::now(); while(running){next+=std::chrono::nanoseconds(1000000000LL/fps.load()); RECT r{40,40,680,680}; InvalidateRect(windowHandle,&r,FALSE); std::this_thread::sleep_until(next); auto now=std::chrono::steady_clock::now(); if(next<now-std::chrono::milliseconds(100)) next=now;}});
 MSG msg; while(GetMessageW(&msg,nullptr,0,0)>0){TranslateMessage(&msg);DispatchMessageW(&msg);} running=false; ticker.join(); monitorThread.join(); timeEndPeriod(1); releaseImages(); if(wic)wic->Release(); if(factory)factory->Release(); DeleteObject(editFont); DeleteObject(font); DeleteObject(editBrush); CoUninitialize(); return 0;
}
