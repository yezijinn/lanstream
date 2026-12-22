#pragma once
#ifndef ETHER_STREAM_GUI_H
#define ETHER_STREAM_GUI_H

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <windows.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <d2d1.h>
#include <dwrite.h>
#include <commctrl.h>

#include "../common/protocol.h"
#include "../common/capture_counters.h"
#include <wrl/client.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

// ---------- 全局错误对象：是什么 / 为什么 / 下一步 / 详情 / 代码 ----------
struct AppError {
    std::wstring what;
    std::wstring why;
    std::wstring next;
    std::wstring detail;
    std::wstring code;
    bool ok() const { return what.empty(); }
    void clear() { what.clear(); why.clear(); next.clear(); detail.clear(); code.clear(); }
    std::wstring text() const;
};

// ---------- 通用工具 ----------
std::wstring utf8ToWide(const std::string& s);
std::string wideToUtf8(const std::wstring& s);
std::wstring win32Reason(DWORD code);
AppError makeWin32Error(const std::wstring& object, DWORD code, const std::wstring& next);
std::wstring exeDir();
std::wstring guiLogPath();
void guiLog(const std::wstring& line);
void setConfigOverride(const std::wstring& path);
std::wstring guiConfigPath();
bool hasConfigOverride();
bool openFolder(const std::wstring& path, AppError* err = nullptr);
bool copyToClipboard(const std::wstring& text, AppError* err = nullptr);
std::wstring nowText();
std::wstring numText(long long n);

// ---------- INI：保留未知键与注释，只替换指定键值 ----------
class IniStore {
public:
    bool load(const std::wstring& path, AppError& err);
    bool save(AppError& err) const;
    std::string get(const std::string& section, const std::string& key,
                    const std::string& def = "") const;
    void set(const std::string& section, const std::string& key, const std::string& value);
    bool exists() const;
    std::wstring path() const { return path_; }

private:
    std::wstring path_;
    std::vector<std::string> lines_;
    bool utf8Bom_ = false;
};

struct ConfigData {
    std::string role;
    std::string senderProtocol = "ether";
    std::string receiverProtocol = "ether";
    std::string adapterGuid;
    std::string targetIp;
    std::string targetMac;
    int port = 4456;
    int listenPort = 4456;
    int crop = 640;
    int fps = 240;
    int quality = 100;
    int maxPayload = static_cast<int>(ether_stream::kDefaultMaxPayload);
    int udpRaw = 0;
    bool udpDxjp = false;
    bool ndi = false;
    bool udpRawChunked = false;
    std::string forwardIp;
    int forwardPort = 4455;

    bool isSender() const { return role == "sender"; }
    void readFrom(const IniStore& ini);
    void writeTo(IniStore& ini) const;
    std::string activeProtocol() const { return isSender() ? senderProtocol : receiverProtocol; }
    std::wstring summary() const;
};

bool parseInt(const std::string& s, int lo, int hi, int& out);
bool isValidIpv4(const std::string& s);
bool isValidMac(const std::string& s);

// ---------- 网卡信息 ----------
struct AdapterInfo {
    std::wstring name;
    std::wstring guid;
    std::wstring ip;
    std::wstring mac;
    unsigned long long speed = 0;
    unsigned long mtu = 0;  // 链路 MTU（字节）；0 表示读取失败
    unsigned long ifIndex = 0;
    bool wifi = false;
    bool up = false;
};
std::vector<AdapterInfo> listSystemAdapters();

// ---------- 诊断 ----------
struct DiagResult {
    std::wstring name;
    int status = 0;  // 0=通过，1=待确认，2=需修复，3=当前不用
    std::wstring why;
    std::wstring next;
    std::wstring detail;
    std::wstring purpose;
};
std::vector<DiagResult> runDiagnostics(const ConfigData& cfg, const IniStore& ini);
void refreshDiagnostics(std::vector<DiagResult>& out, const ConfigData& cfg, const IniStore& ini);
bool isProcessElevated();

// ---------- 引擎进程 ----------
class EngineProcess {
public:
    ~EngineProcess();
    bool running() const;
    bool hasExited(DWORD* code) const;
    DWORD pid() const { return pid_; }
    DWORD exitCode() const;
    bool start(const std::wstring& role, const std::wstring& configPath, AppError& err);
    bool stop(AppError& err);
    void refreshLog();
    void clearLog();
    const std::vector<std::wstring>& logLines() const { return lines_; }
    double fps() const { return fps_; }
    const ether_stream::CaptureCounters& captureCounters() const { return captureCounters_; }
    bool lowFps() const { return lowFps_; }
    unsigned long long runSeconds() const;
    std::wstring logPath() const;

private:
    void closeHandles();  // 关闭进程/线程/Job 句柄并归零运行时长；析构、重启、停止、自然退出共用
    HANDLE hProc_ = nullptr;
    HANDLE hThread_ = nullptr;
    HANDLE hJob_ = nullptr;  // Job 对象：GUI 异常退出时由系统一并结束引擎，避免残留进程
    DWORD pid_ = 0;
    DWORD exitCode_ = 0;
    unsigned long long startTick_ = 0;
    std::vector<std::wstring> lines_;
    double fps_ = -1.0;
    bool lowFps_ = false;
    ether_stream::CaptureCounters captureCounters_{};
    std::wstring logPath_;
    long long logReadSize_ = -1;
};

// ---------- 共享内存预览（只读 SHM 头） ----------
class Preview {
public:
    void tick(ID2D1RenderTarget* rt, ID2D1Factory* factory);
    // 停止/重启/切换角色/退出时主动释放映射与位图缓存。
    // 不调用会导致 receiver.exe 退出后旧 SHM 句柄与位图一直被 GUI 持有。
    void reset();
    ID2D1Bitmap* bitmap() const { return bitmap_.Get(); }
    const std::wstring& status() const { return status_; }
    int width() const { return width_; }
    int height() const { return height_; }

private:
    void closeMapping();  // 统一关闭缓存映射，成功/失败路径共用
    HANDLE hMap_ = nullptr;
    unsigned char* view_ = nullptr;
    size_t viewSize_ = 0;
    int mappedW_ = 0;
    int mappedH_ = 0;

    Microsoft::WRL::ComPtr<ID2D1Bitmap> bitmap_;
    std::wstring status_ = L"等待接收端启动";
    int width_ = 0;
    int height_ = 0;
    int statusW_ = 0;
    int statusH_ = 0;
    bool statusWaiting_ = false;
    unsigned long lastTick_ = 0;
    unsigned long long lastFrameTime_ = 0;
};

#endif // ETHER_STREAM_GUI_H
