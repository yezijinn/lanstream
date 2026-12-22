// gui.cpp - 通用工具、INI、诊断、进程、预览实现
#include "gui.h"
#include "../automation/ndi_io_sample.h"
#include "../common/ndi_runtime.h"
#include "../common/protocol.h"
#include "../common/jpeg_quality.h"

#include <wrl/client.h>
#include <wincodec.h>
#include <tlhelp32.h>
#include <winsvc.h>
#include <shlobj.h>
#include <shellapi.h>
#include <cctype>
#include <cwctype>
#include <cmath>
#include <iterator>
#include <mutex>
#include <algorithm>

using Microsoft::WRL::ComPtr;

static std::wstring g_configOverride;

void setConfigOverride(const std::wstring& path) { g_configOverride = path; }
bool hasConfigOverride() { return !g_configOverride.empty(); }

std::wstring exeDir() {
    wchar_t buf[MAX_PATH]{};
    DWORD n = ::GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring p(buf, n ? n : 0);
    size_t slash = p.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring(L".\\") : p.substr(0, slash + 1);
}

static bool fileExistsW(const std::wstring& p) {
    return ::GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}

static std::wstring fullPathW(const std::wstring& p) {
    wchar_t buf[MAX_PATH * 2]{};
    DWORD n = ::GetFullPathNameW(p.c_str(), static_cast<DWORD>(MAX_PATH * 2), buf, nullptr);
    return n > 0 ? std::wstring(buf, n) : p;
}

std::wstring guiConfigPath() {
    if (!g_configOverride.empty()) return g_configOverride;
    std::wstring dir = exeDir();
    // 便携模式：exe 旁 LanStream.ini；兼容旧布局：exe 旁 config.ini；
    // 项目布局：exe 在 bin，配置在上一级；最后回落到 LOCALAPPDATA。
    std::wstring candidates[] = {
        dir + L"LanStream.ini",
        dir + L"config.ini",
        dir + L"..\\config.ini",
    };
    for (const std::wstring& c : candidates) {
        if (fileExistsW(c)) return fullPathW(c);
    }
    wchar_t base[MAX_PATH]{};
    DWORD n = ::GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        std::wstring d = std::wstring(base) + L"\\LanStream";
        ::CreateDirectoryW(d.c_str(), nullptr);
        std::wstring c = d + L"\\config.ini";
        if (fileExistsW(c)) return c;
    }
    return dir + L"config.ini";
}

std::wstring guiLogPath() { return exeDir() + L"gui.log"; }

void guiLog(const std::wstring& line) {
    static std::mutex mtx;
    std::lock_guard<std::mutex> lk(mtx);
    const std::wstring path = guiLogPath();
    // 8MB 上限：超限保留末尾约 4MB，且从完整行边界开始，避免半行/UTF-8 截断。
    constexpr unsigned long long kMax = 8ULL * 1024 * 1024;
    constexpr unsigned long long kKeep = 4ULL * 1024 * 1024;
    HANDLE h = ::CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                             FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER sz{};
    if (::GetFileSizeEx(h, &sz) && sz.QuadPart > static_cast<LONGLONG>(kMax)) {
        ::CloseHandle(h);
        h = nullptr;
        std::ifstream in(path, std::ios::binary);
        if (in) {
            in.seekg(0, std::ios::end);
            std::streamoff total = in.tellg();
            std::streamoff start = total > static_cast<std::streamoff>(kKeep)
                                       ? total - static_cast<std::streamoff>(kKeep) : 0;
            in.seekg(start, std::ios::beg);
            std::string tail(static_cast<size_t>(total - start), '\0');
            in.read(tail.data(), static_cast<std::streamsize>(tail.size()));
            in.close();
            if (start > 0) {
                size_t nl = tail.find('\n');
                if (nl != std::string::npos) tail.erase(0, nl + 1);
            }
            // 临时文件 + 原子替换：避免截断到一半时其他进程读到半成品。
            std::wstring tmp = path + L".rotate.tmp";
            {
                std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
                if (out) out.write(tail.data(), static_cast<std::streamsize>(tail.size()));
            }
            if (::GetFileAttributesW(tmp.c_str()) != INVALID_FILE_ATTRIBUTES) {
                ::ReplaceFileW(path.c_str(), tmp.c_str(), nullptr, 0, nullptr, nullptr);
                ::DeleteFileW(tmp.c_str());  // ReplaceFile 成功后 tmp 已消失，失败时清理
            }
        }
        h = ::CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                          FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_ALWAYS,
                          FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    if (h != INVALID_HANDLE_VALUE) {
        std::string s = wideToUtf8(nowText() + L" " + line + L"\n");
        ::SetFilePointerEx(h, LARGE_INTEGER{}, nullptr, FILE_END);
        DWORD written = 0;
        ::WriteFile(h, s.data(), static_cast<DWORD>(s.size()), &written, nullptr);
        ::CloseHandle(h);
    }
}

std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int n = ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<size_t>(n), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &w[0], n);
    w.resize(static_cast<size_t>(n - 1));
    return w;
}

std::string wideToUtf8(const std::wstring& s) {
    if (s.empty()) return {};
    int n = ::WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string u(static_cast<size_t>(n), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, &u[0], n, nullptr, nullptr);
    u.resize(static_cast<size_t>(n - 1));
    return u;
}

std::wstring win32Reason(DWORD code) {
    wchar_t* p = nullptr;
    DWORD n = ::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                               FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code,
                               MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                               reinterpret_cast<LPWSTR>(&p), 0, nullptr);
    std::wstring r = (n && p) ? std::wstring(p, n) : L"系统未提供描述";
    if (!r.empty() && (r.back() == L'\r' || r.back() == L'\n')) r.pop_back();
    if (!r.empty() && r.back() == L'\n') r.pop_back();
    if (p) ::LocalFree(p);
    return r;
}

AppError makeWin32Error(const std::wstring& object, DWORD code, const std::wstring& next) {
    AppError e;
    e.what = object + L"失败";
    e.why = L"系统返回 Win32 错误 " + std::to_wstring(code) + L"(0x" +
            [&] { wchar_t b[16]; swprintf_s(b, L"%08X", code); return std::wstring(b); }() +
            L")：" + win32Reason(code);
    e.next = next;
    e.detail = L"Win32 错误码=" + std::to_wstring(code);
    e.code = L"WIN32_" + std::to_wstring(code);
    return e;
}

std::wstring numText(long long n) { return std::to_wstring(n); }

std::wstring nowText() {
    SYSTEMTIME t{};
    ::GetLocalTime(&t);
    wchar_t b[64]{};
    swprintf_s(b, L"%04d-%02d-%02d %02d:%02d:%02d", t.wYear, t.wMonth, t.wDay,
               t.wHour, t.wMinute, t.wSecond);
    return b;
}

std::wstring AppError::text() const {
    return L"是什么：" + what + L"\n为什么：" + why + L"\n下一步：" + next +
           L"\n详情：" + detail + L"\n代码：" + code;
}

static void setClipError(AppError* err, const std::wstring& object, const std::wstring& why,
                         const std::wstring& next, const std::wstring& detail,
                         const std::wstring& code) {
    if (!err) return;
    err->what = object + L"失败";
    err->why = why;
    err->next = next;
    err->detail = detail;
    err->code = code;
}

bool openFolder(const std::wstring& path, AppError* err) {
    HINSTANCE r = ::ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    INT_PTR rc = reinterpret_cast<INT_PTR>(r);
    if (rc > 32) return true;
    // ShellExecute 返回的是原因码而非 Win32 错误码，GetLastError 在此不可信。
    setClipError(err, L"打开目录", L"ShellExecuteW 返回 " + std::to_wstring(rc) +
                 L"，系统未能打开该目录。",
                 L"手动打开：" + path + L"；或检查目录是否存在、是否有访问权限。",
                 L"目标=" + path, L"SHELL_EXEC_" + std::to_wstring(rc));
    return false;
}

bool copyToClipboard(const std::wstring& text, AppError* err) {
    if (!::OpenClipboard(nullptr)) {
        DWORD code = ::GetLastError();
        if (err) *err = makeWin32Error(L"打开剪贴板", code,
            L"关闭其他占用剪贴板的程序后重试，或手动选中内容复制。");
        return false;
    }
    BOOL ok = ::EmptyClipboard();
    DWORD code = ok ? 0 : ::GetLastError();
    if (ok) {
        size_t bytes = (text.size() + 1) * sizeof(wchar_t);
        HGLOBAL h = ::GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (h) {
            wchar_t* p = static_cast<wchar_t*>(::GlobalLock(h));
            if (p) {
                memcpy(p, text.c_str(), bytes);
                ::GlobalUnlock(h);
                ok = ::SetClipboardData(CF_UNICODETEXT, h) != nullptr;
                if (!ok) { code = ::GetLastError(); ::GlobalFree(h); }
            } else {
                code = ::GetLastError();
                ok = FALSE;
                ::GlobalFree(h);
            }
        } else { code = ::GetLastError(); ok = FALSE; }
    }
    ::CloseClipboard();
    if (!ok) {
        setClipError(err, L"写入剪贴板",
            L"系统返回 Win32 错误 " + std::to_wstring(code) + L"(0x" +
            [&] { wchar_t b[16]; swprintf_s(b, L"%08X", code); return std::wstring(b); }() +
            L")：" + win32Reason(code) + L"。",
            L"关闭其他占用剪贴板的程序后重试，或手动选中内容复制。",
            L"Win32 错误码=" + std::to_wstring(code) + L"；文本长度=" +
            std::to_wstring(text.size()), L"WIN32_" + std::to_wstring(code));
    }
    return ok != FALSE;
}

static std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

bool IniStore::exists() const {
    return ::GetFileAttributesW(path_.c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool IniStore::load(const std::wstring& path, AppError& err) {
    path_ = path;
    lines_.clear();
    utf8Bom_ = false;
    std::ifstream f(path_, std::ios::binary);
    if (!f) {
        err.what = L"找不到配置文件";
        err.why = L"路径：" + path_ + L"。文件不存在或没有读取权限。";
        err.next = L"先运行一次向导生成配置，或把已有 config.ini 放到程序目录。";
        err.detail = L"配置路径=" + path_;
        err.code = L"CFG_MISSING";
        return false;
    }
    std::string raw((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (raw.compare(0, 2, "\xFF\xFE") == 0 || raw.compare(0, 2, "\xFE\xFF") == 0) {
        err.what = L"配置文件编码不支持";
        err.why = L"文件是 UTF-16 编码，本程序只接受 UTF-8 或 GBK/ANSI。";
        err.next = L"用记事本另存为 UTF-8，或重新运行向导覆盖配置。";
        err.detail = L"配置路径=" + path_;
        err.code = L"CFG_UTF16";
        return false;
    }
    // 按行拆分，保留 CRLF 与注释
    utf8Bom_ = raw.compare(0, 3, "\xEF\xBB\xBF") == 0;
    size_t pos = utf8Bom_ ? 3 : 0;
    while (pos < raw.size()) {
        size_t e = raw.find('\n', pos);
        if (e == std::string::npos) { lines_.push_back(raw.substr(pos)); break; }
        lines_.push_back(raw.substr(pos, e - pos + 1));
        pos = e + 1;
    }
    return true;
}

bool IniStore::save(AppError& err) const {
    std::wstring tmp = path_ + L".tmp";
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) {
        err.what = L"保存配置失败";
        err.why = L"无法创建临时文件：" + tmp + L"。目录可能不可写。";
        err.next = L"检查程序目录写入权限，或以管理员身份运行后重试。";
        err.detail = L"配置路径=" + path_;
        err.code = L"CFG_WRITE";
        return false;
    }
    if (utf8Bom_) f.write("\xEF\xBB\xBF", 3);
    for (const std::string& line : lines_) f.write(line.data(), static_cast<std::streamsize>(line.size()));
    f.close();
    if (!f) {
        err.what = L"保存配置失败";
        err.why = L"写入临时文件后关闭失败，磁盘可能已满。";
        err.next = L"检查磁盘空间后重试。";
        err.detail = L"配置路径=" + tmp;
        err.code = L"CFG_WRITE";
        return false;
    }
    // 杀毒/索引器可能在替换瞬间短暂占用目标或临时文件，重试后再退化。
    DWORD rc = 0;
    for (int i = 0; i < 10; ++i) {
        if (::ReplaceFileW(path_.c_str(), tmp.c_str(), nullptr, 0, nullptr, nullptr)) {
            return true;
        }
        rc = ::GetLastError();
        if (rc != ERROR_SHARING_VIOLATION && rc != ERROR_LOCK_VIOLATION &&
            rc != ERROR_ACCESS_DENIED) {
            break;
        }
        ::Sleep(100);
    }
    // 目标不存在或 ReplaceFile 不可用时，退化为 MoveFile。
    if (::MoveFileExW(tmp.c_str(), path_.c_str(),
                      MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return true;
    }
    rc = ::GetLastError();
    err = makeWin32Error(L"替换配置文件", rc, L"关闭占用配置文件的程序后重试。");
    return false;
}

std::string IniStore::get(const std::string& section, const std::string& key,
                          const std::string& def) const {
    bool inSection = false;
    for (const std::string& line : lines_) {
        std::string s = trim(line.substr(0, line.find_first_of(";#")));
        if (s.empty()) continue;
        if (s.front() == '[') {
            const size_t end = s.find(']');
            if (end != std::string::npos)
                inSection = _stricmp(trim(s.substr(1, end - 1)).c_str(), section.c_str()) == 0;
            continue;
        }
        if (!inSection) continue;
        size_t eq = s.find('=');
        if (eq == std::string::npos) continue;
        if (_stricmp(trim(s.substr(0, eq)).c_str(), key.c_str()) == 0)
            return trim(s.substr(eq + 1));
    }
    return def;
}

void IniStore::set(const std::string& section, const std::string& key, const std::string& value) {
    bool inSection = false;
    size_t insertAt = std::string::npos;
    for (size_t i = 0; i < lines_.size(); ++i) {
        auto& line = lines_[i];
        const size_t comment = line.find_first_of(";#");
        const size_t newline = line.find_first_of("\r\n");
        std::string s = trim(line.substr(0, comment));
        if (s.empty()) continue;
        if (s.front() == '[') {
            const size_t end = s.find(']');
            if (end == std::string::npos) continue;
            inSection = _stricmp(trim(s.substr(1, end - 1)).c_str(), section.c_str()) == 0;
            if (inSection && insertAt == std::string::npos) insertAt = i + 1;
            continue;
        }
        if (!inSection) continue;
        size_t eq = s.find('=');
        if (eq == std::string::npos) continue;
        if (_stricmp(trim(s.substr(0, eq)).c_str(), key.c_str()) != 0) continue;
        const std::string tail = comment != std::string::npos ? " " + line.substr(comment)
                               : newline != std::string::npos ? line.substr(newline) : "";
        line = key + " = " + value + tail;
        return;
    }
    if (insertAt == std::string::npos || insertAt == lines_.size()) {
        if (!lines_.empty() && lines_.back().back() != '\n') lines_.back() += '\n';
        if (insertAt == std::string::npos) lines_.push_back("[" + section + "]\n");
        lines_.push_back(key + " = " + value + "\n");
    } else {
        lines_.insert(lines_.begin() + static_cast<std::ptrdiff_t>(insertAt),
                      key + " = " + value + "\n");
    }
}

bool parseInt(const std::string& s, int lo, int hi, int& out) {
    if (s.empty()) return false;
    char* end = nullptr;
    long v = strtol(s.c_str(), &end, 10);
    if (*end != '\0' || v < lo || v > hi) return false;
    out = static_cast<int>(v);
    return true;
}

bool isValidIpv4(const std::string& s) {
    IN_ADDR a{};
    return ::inet_pton(AF_INET, s.c_str(), &a) == 1;
}

bool isValidMac(const std::string& s) {
    if (s.size() != 17) return false;
    for (size_t i = 0; i < 17; ++i) {
        if (i % 3 == 2) { if (s[i] != ':') return false; }
        else if (!isxdigit(static_cast<unsigned char>(s[i]))) return false;
    }
    return true;
}

void ConfigData::readFrom(const IniStore& ini) {
    role = ini.get("App", "role");
    senderProtocol = ini.get("Sender", "protocol", "ether");
    receiverProtocol = ini.get("Receiver", "protocol", "ether");
    const char* sec = role == "receiver" ? "Receiver" : "Sender";
    adapterGuid = ini.get(sec, "adapter_guid");
    targetIp = ini.get("Sender", "target_ip");
    targetMac = ini.get("Sender", "target_mac");
    port = std::atoi(ini.get("Sender", "port", "4456").c_str());
    listenPort = std::atoi(ini.get("Receiver", "listen_port", "4456").c_str());
    crop = std::atoi(ini.get("Sender", "crop", "640").c_str());
    fps = std::atoi(ini.get("Sender", "fps", "240").c_str());
    quality = ether_stream::jpegQuality(std::atoi(ini.get("Sender", "quality", "100").c_str()));
    maxPayload = std::atoi(ini.get("Sender", "max_payload", std::to_string(ether_stream::kDefaultMaxPayload)).c_str());
    udpRaw = std::atoi(ini.get("Sender", "udp_raw", "0").c_str());
    udpDxjp = ini.get("Sender", "udp_dxjp") == "1";
    ndi = ini.get("Sender", "ndi") == "1";
    udpRawChunked = ini.get("Sender", "udp_raw_chunked") == "1";
    forwardIp = ini.get("Receiver", "udp_forward_ip");
    forwardPort = std::atoi(ini.get("Receiver", "udp_forward_port", "4455").c_str());
}

void ConfigData::writeTo(IniStore& ini) const {
    ini.set("App", "role", role);
    ini.set("Sender", "protocol", senderProtocol);
    ini.set("Receiver", "protocol", receiverProtocol);
    ini.set("Sender", "adapter_guid", adapterGuid);
    // 接收端也写一份：readFrom 按角色从 [Receiver] 读，缺此项会丢失网卡选择。
    ini.set("Receiver", "adapter_guid", adapterGuid);
    ini.set("Sender", "target_ip", targetIp);
    ini.set("Sender", "target_mac", targetMac);
    ini.set("Sender", "port", std::to_string(port));
    ini.set("Receiver", "listen_port", std::to_string(listenPort));
    ini.set("Sender", "crop", std::to_string(crop));
    ini.set("Sender", "fps", std::to_string(fps));
    ini.set("Sender", "quality", std::to_string(quality));
    ini.set("Sender", "max_payload", std::to_string(maxPayload));
    ini.set("Sender", "udp_raw", std::to_string(udpRaw));
    ini.set("Sender", "udp_dxjp", udpDxjp ? "1" : "0");
    ini.set("Sender", "ndi", ndi ? "1" : "0");
    ini.set("Sender", "udp_raw_chunked", udpRawChunked ? "1" : "0");
    ini.set("Receiver", "udp_forward_ip", forwardIp);
    ini.set("Receiver", "udp_forward_port", std::to_string(forwardPort));
}

std::wstring ConfigData::summary() const {
    if (isSender() && ndi) {
        return L"角色：发送端\n连接方式：NDI High Bandwidth\n来源：LanStream\n裁剪：" +
               std::to_wstring(crop) + L"\n帧率：" + std::to_wstring(fps);
    }
    if (!isSender() && receiverProtocol == "ndi") {
        return L"角色：接收端\n连接方式：NDI\n裁剪：" +
               std::to_wstring(crop) + L"×" + std::to_wstring(crop) +
               L"\nUDP 转发地址：" + utf8ToWide(forwardIp) + L":" + std::to_wstring(forwardPort);
    }
    std::wstring proto = activeProtocol() == "udp" ? L"WiFi/路由器 UDP" : L"网线直连 ETHER";
    return L"角色：" + std::wstring(isSender() ? L"发送端" : L"接收端") +
           L"\n连接方式：" + proto +
           L"\n网卡：" + utf8ToWide(adapterGuid.empty() ? std::string("(自动选择)") : adapterGuid) +
           L"\n对端/端口：" + utf8ToWide(isSender() ? targetIp : std::string()) +
           (isSender() ? L":" + std::to_wstring(port) : L"监听 " + std::to_wstring(listenPort)) +
           L"\n分片：" + std::to_wstring(maxPayload) + L" 字节\n裁剪：" + std::to_wstring(crop);
}

// ---------- 诊断 ----------
std::vector<AdapterInfo> listSystemAdapters() {
    std::vector<AdapterInfo> out;
    ULONG size = 0;
    if (::GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                               GAA_FLAG_SKIP_DNS_SERVER, nullptr, nullptr, &size) != ERROR_BUFFER_OVERFLOW)
        return out;
    std::vector<unsigned char> buf(size);
    auto* head = reinterpret_cast<IP_ADAPTER_ADDRESSES*>(buf.data());
    if (::GetAdaptersAddresses(AF_UNSPEC, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                               GAA_FLAG_SKIP_DNS_SERVER, nullptr, head, &size) != NO_ERROR)
        return out;
    for (auto* a = head; a; a = a->Next) {
        if (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
        // ETHER 可用没有 IPv4 的有线网卡，UDP 专用的筛选由向导完成。
        // 排除 Meta/VPN/TAP/WSL vEthernet 等虚拟网卡，避免向导默认选中它们。
        if (a->IfType != IF_TYPE_ETHERNET_CSMACD && a->IfType != IF_TYPE_IEEE80211)
            continue;
        if (a->PhysicalAddressLength != 6) continue;
        AdapterInfo info;
        info.name = a->FriendlyName ? a->FriendlyName : L"(未命名)";
        info.wifi = a->IfType == IF_TYPE_IEEE80211;
        info.up = a->OperStatus == IfOperStatusUp;
        info.speed = a->TransmitLinkSpeed;
        info.ifIndex = a->IfIndex;
        // MTU 优先取 IP_ADAPTER_ADDRESSES.Mtu；仅有线网卡且驱动填写时才有效。
        // 无线网卡该字段常为 0，用 GetIpInterfaceEntry(IPv4) 兜底。
        info.mtu = a->Mtu;
        if (info.mtu == 0) {
            MIB_IPINTERFACE_ROW row{};
            row.Family = AF_INET;
            row.InterfaceLuid = a->Luid;
            row.InterfaceIndex = a->IfIndex;
            if (::GetIpInterfaceEntry(&row) == NO_ERROR && row.NlMtu > 0)
                info.mtu = row.NlMtu;
        }
        if (a->PhysicalAddressLength == 6) {
            wchar_t mac[18]{};
            swprintf_s(mac, L"%02X:%02X:%02X:%02X:%02X:%02X", a->PhysicalAddress[0],
                       a->PhysicalAddress[1], a->PhysicalAddress[2], a->PhysicalAddress[3],
                       a->PhysicalAddress[4], a->PhysicalAddress[5]);
            info.mac = mac;
        }
        // 地址可能是 \Device\NPF_{GUID}（含前缀）或纯 {GUID}。
        // 只取最后的 {36字符}，避免匹配失败导致向导推荐网卡失效。
        if (a->AdapterName) {
            std::wstring an = utf8ToWide(a->AdapterName ? a->AdapterName : "");
            size_t lb = an.find_last_of(L'{');
            size_t rb = an.find_last_of(L'}');
            if (lb != std::wstring::npos && rb != std::wstring::npos &&
                rb > lb && rb - lb == 37) {
                std::wstring g = an.substr(lb + 1, 36);
                std::transform(g.begin(), g.end(), g.begin(), ::towupper);
                info.guid = L"\\Device\\NPF_{" + g + L"}";
            }
        }
        for (auto* u = a->FirstUnicastAddress; u; u = u->Next) {
            if (u->Address.lpSockaddr->sa_family == AF_INET) {
                wchar_t ip[INET_ADDRSTRLEN]{};
                ::InetNtopW(AF_INET, &reinterpret_cast<sockaddr_in*>(u->Address.lpSockaddr)->sin_addr,
                            ip, INET_ADDRSTRLEN);
                info.ip = ip;
                break;
            }
        }
        if (info.guid.empty()) continue;
        std::wstring lower = info.name;
        std::transform(lower.begin(), lower.end(), lower.begin(), ::towlower);
        if (lower.find(L"vethernet") != std::wstring::npos ||
            lower.find(L"wsl") != std::wstring::npos ||
            lower.find(L"meta") != std::wstring::npos ||
            lower.find(L"vpn") != std::wstring::npos ||
            lower.find(L"tap") != std::wstring::npos ||
            lower.find(L"tun") != std::wstring::npos ||
            lower.find(L"bluetooth") != std::wstring::npos ||
            lower.find(L"loopback") != std::wstring::npos)
            continue;
        out.push_back(info);
    }
    // 向导取首项为推荐网卡：按 Up > 速率 > 有线优先 > 名称排序。
    std::sort(out.begin(), out.end(), [](const AdapterInfo& x, const AdapterInfo& y) {
        if (x.up != y.up) return x.up > y.up;
        if (x.speed != y.speed) return x.speed > y.speed;
        if (x.wifi != y.wifi) return !x.wifi && y.wifi;
        return x.name < y.name;
    });
    return out;
}

static DiagResult makeDiag(const std::wstring& name, int status,
                           const std::wstring& why, const std::wstring& next,
                           const std::wstring& detail = L"") {
    DiagResult r;
    r.name = name; r.status = status; r.why = why; r.next = next; r.detail = detail;
    return r;
}

// 配置里的 adapter_guid 可能是 \Device\NPF_{GUID} 或裸 {GUID}；
// 只取末尾 {36 字符} 做大小写不敏感比较（与 check_config.ps1 / listSystemAdapters 一致）。
static std::wstring guidBody(const std::wstring& s) {
    size_t lb = s.find_last_of(L'{');
    size_t rb = s.find_last_of(L'}');
    if (lb == std::wstring::npos || rb == std::wstring::npos || rb <= lb || rb - lb != 37)
        return std::wstring();
    return s.substr(lb, rb - lb + 1);
}
static bool guidEqual(const std::wstring& a, const std::wstring& b) {
    std::wstring x = guidBody(a), y = guidBody(b);
    if (x.empty() || y.empty()) return false;
    return ::_wcsicmp(x.c_str(), y.c_str()) == 0;
}

bool isProcessElevated() {
    HANDLE tok = nullptr;
    bool elevated = false;
    if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &tok)) {
        TOKEN_ELEVATION elev{};
        DWORD len = 0;
        if (::GetTokenInformation(tok, TokenElevation, &elev, sizeof(elev), &len))
            elevated = elev.TokenIsElevated != 0;
        ::CloseHandle(tok);
    }
    return elevated;
}

void refreshDiagnostics(std::vector<DiagResult>& out, const ConfigData& cfg, const IniStore& ini) {
    out.clear();
    const bool ndi = (cfg.isSender() && cfg.ndi) || (!cfg.isSender() && cfg.receiverProtocol == "ndi");
    const auto proto = cfg.activeProtocol();
    const bool ether = !ndi && (proto == "ether" || proto == "auto");
    {
        DWORD error = ERROR_SUCCESS;
        if (const auto module = ndi_runtime::load(error)) {
            const bool usable = GetProcAddress(module, "NDIlib_initialize") &&
                GetProcAddress(module, cfg.isSender() ? "NDIlib_send_create" : "NDIlib_recv_create_v3");
            FreeLibrary(module);
            out.push_back(makeDiag(L"NDI 6 Runtime", usable ? 0 : 2,
                usable ? L"已加载 x64 运行库，找到当前角色所需的创建接口。" : L"运行库缺少当前角色所需的 NDI 接口。",
                usable ? L"无需操作。" : L"重新安装 NDI 6 x64 Runtime 后再检查。"));
        } else {
            out.push_back(makeDiag(L"NDI 6 Runtime", 2,
                error == ERROR_FILE_NOT_FOUND ? L"未找到 x64 运行库。" : L"Windows 无法加载 x64 运行库。",
                L"从 https://ndi.link/NDIRedistV6 安装或修复后重试。",
                L"Windows 错误码=" + std::to_wstring(error)));
        }
        {
            const bool hasSource = !ini.get("Receiver", "ndi_source").empty();
            out.push_back(makeDiag(L"NDI 源", hasSource ? 0 : 1,
                hasSource ? L"配置已保存 NDI 源。" : L"尚未选择 NDI 源。",
                L"在运行页点击「搜索 NDI 源」，确认发送端在线。"));
        }
    }
    // 1. 管理员权限
    {
        bool admin = isProcessElevated();
        if (admin) out.push_back(makeDiag(L"管理员权限", 0, L"当前已获得管理员权限。", L"无需操作。"));
        else out.push_back(makeDiag(L"管理员权限", cfg.activeProtocol() == "udp" ? 1 : 2,
            L"当前没有管理员权限。UDP 模式不需要；ETHER 抓包必须管理员。",
            L"ETHER 模式请右键 LanStream.exe 选“以管理员身份运行”；或改用 UDP 模式。"));
    }
    // 2. wpcap.dll / Npcap 服务
    {
        wchar_t sys[MAX_PATH]{};
        ::GetSystemDirectoryW(sys, MAX_PATH);
        std::wstring dll = std::wstring(sys) + L"\\wpcap.dll";
        bool hasDll = ::GetFileAttributesW(dll.c_str()) != INVALID_FILE_ATTRIBUTES ||
            ::GetFileAttributesW((std::wstring(sys) + L"\\Npcap\\wpcap.dll").c_str()) != INVALID_FILE_ATTRIBUTES;
        SC_HANDLE scm = ::OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
        SC_HANDLE svc = scm ? ::OpenServiceW(scm, L"npcap", SERVICE_QUERY_STATUS) : nullptr;
        SERVICE_STATUS ss{};
        bool svcRunning = svc && ::QueryServiceStatus(svc, &ss) && ss.dwCurrentState == SERVICE_RUNNING;
        if (svc) ::CloseServiceHandle(svc);
        if (scm) ::CloseServiceHandle(scm);
        if (hasDll && svcRunning)
            out.push_back(makeDiag(L"Npcap 驱动与服务", 0, L"wpcap.dll 存在，Npcap 服务正在运行。", L"无需操作。"));
        else
            out.push_back(makeDiag(L"Npcap 驱动与服务", cfg.activeProtocol() == "udp" ? 1 : 2,
                L"wpcap.dll 或服务状态异常。ETHER 抓包依赖 Npcap；UDP 模式不需要。",
                L"到 https://npcap.com 下载安装 Npcap，安装时勾选“WinPcap API 兼容模式”，然后重启。",
                L"wpcap.dll=" + std::wstring(hasDll ? L"存在" : L"缺失") +
                L" Npcap服务=" + std::wstring(svcRunning ? L"运行中" : L"未运行")));
    }
    // 3. 配置文件
    {
        if (ini.exists())
            out.push_back(makeDiag(L"配置文件", 0, L"找到配置文件，编码可读。", L"无需操作。", ini.path()));
        else
            out.push_back(makeDiag(L"配置文件", 2, L"找不到配置文件。",
                L"运行一次向导生成配置，或把 config.ini 放到程序目录。", ini.path()));
    }
    // 4. 角色
    {
        if (cfg.role == "sender" || cfg.role == "receiver")
            out.push_back(makeDiag(L"角色", 0,
                L"已选择角色：" + std::wstring(cfg.isSender() ? L"发送端" : L"接收端") + L"。",
                L"两台电脑必须选择相反角色。"));
        else
            out.push_back(makeDiag(L"角色", 2, L"配置里没有有效的角色。",
                L"在设置页选择发送端或接收端，或运行一次向导。", L"当前值=" + utf8ToWide(cfg.role)));
    }
    // 5. adapter_guid 匹配
    {
        auto adapters = listSystemAdapters();
        bool found = false;
        for (const AdapterInfo& a : adapters)
            if (wideToUtf8(a.guid) == cfg.adapterGuid) { found = true; break; }
        if (cfg.adapterGuid.empty())
            out.push_back(makeDiag(L"网卡选择", cfg.activeProtocol() == "udp" ? 0 : 1,
                L"未指定网卡，程序将自动选择。",
                cfg.activeProtocol() == "udp" ? L"无需操作。" : L"ETHER 模式建议在设置页选定具体网卡。"));
        else if (found)
            out.push_back(makeDiag(L"网卡选择", 0, L"配置的网卡在本机存在。", L"无需操作。",
                                   utf8ToWide(cfg.adapterGuid)));
        else
            out.push_back(makeDiag(L"网卡选择", 2, L"配置的网卡编号在本机找不到。",
                L"到设置页重新选择网卡，或运行一次向导自动检测。",
                L"配置值=" + utf8ToWide(cfg.adapterGuid)));
    }
    // 6. 网卡链路：按配置网卡精确匹配，不用全局最大速率掩盖真实链路（N3）
    {
        auto adapters = listSystemAdapters();
        const AdapterInfo* cfgAdapter = nullptr;
        if (!cfg.adapterGuid.empty()) {
            std::wstring want = utf8ToWide(cfg.adapterGuid);
            for (const AdapterInfo& a : adapters)
                if (guidEqual(a.guid, want)) { cfgAdapter = &a; break; }
        }
        if (cfg.adapterGuid.empty()) {
            if (cfg.activeProtocol() == "udp")
                out.push_back(makeDiag(L"网卡链路", 0,
                    L"未指定网卡：UDP 将使用系统默认路由。",
                    L"无需操作；如需绑定特定网卡，到设置页选择。",
                    L"协议=UDP"));
            else
                out.push_back(makeDiag(L"网卡链路", 1,
                    L"未指定网卡：ETHER 将由引擎自动选择最快已连接网卡。",
                    L"建议到设置页固定网卡，避免换机或插拔后选错；配置值=空。",
                    L"协议=ETHER；自动选卡"));
        } else if (!cfgAdapter)
            out.push_back(makeDiag(L"网卡链路", 2,
                L"按配置找不到对应的网卡，无法确认链路速率与 MTU。",
                L"到设置页重新选择本机网卡，或运行一次向导自动检测；配置值=" + utf8ToWide(cfg.adapterGuid),
                L"配置值=" + utf8ToWide(cfg.adapterGuid)));
        else if (!cfgAdapter->up)
            out.push_back(makeDiag(L"网卡链路", 2,
                L"配置的网卡当前未连接（Down），无法发送。",
                L"检查网线/Wi-Fi 连接，或在设置页改选已连接的网卡。",
                L"网卡=" + cfgAdapter->name));
        else
            out.push_back(makeDiag(L"网卡链路", 0,
                L"配置网卡：" + cfgAdapter->name +
                    L"，速率约 " + std::to_wstring(cfgAdapter->speed / 1000000ULL) + L" Mbps，MTU=" +
                    (cfgAdapter->mtu ? std::to_wstring(cfgAdapter->mtu) : L"未知") + L"。",
                L"无需操作。",
                L"网卡=" + cfgAdapter->name));
    }
    // 7. 分片大小影响发送端，接收端按协议头重组。
    if (cfg.isSender()) {
        const bool udp = cfg.activeProtocol() == "udp";
        std::wstring detail = L"当前值=" + std::to_wstring(cfg.maxPayload);
        if (cfg.maxPayload < 64 || cfg.maxPayload > 9000)
            out.push_back(makeDiag(L"分片与 MTU", 2, L"分片大小不在 64..9000 范围内。",
                L"在设置页改为 1200（UDP）或 1400（直连）。", detail));
        else if (udp && cfg.maxPayload + ether_stream::fragmentMtuOverhead(true) > 1500)
            out.push_back(makeDiag(L"分片与 MTU", 1,
                L"当前 UDP 分片加上协议头后超过 1500 字节。",
                L"普通网络建议改为 1200；使用巨型帧时请确认整条链路的 MTU。", detail));
        else if (!udp) {
            // 找配置网卡（与"网卡链路"同源）
            auto adapters = listSystemAdapters();
            const AdapterInfo* cfgAdapter = nullptr;
            std::wstring want = utf8ToWide(cfg.adapterGuid);
            for (const AdapterInfo& a : adapters)
                if (guidEqual(a.guid, want)) { cfgAdapter = &a; break; }
            ULONG frame = static_cast<ULONG>(cfg.maxPayload) + ether_stream::fragmentMtuOverhead(false);
            if (!cfgAdapter || cfgAdapter->mtu == 0) {
                out.push_back(makeDiag(L"分片与 MTU", 1,
                    L"无法确定当前网卡 MTU，不能确认该分片是否可用。",
                    L"在设置页选定网卡。普通直连可用 1400，巨型帧须在链路两端开启。",
                    detail + L" 所需 MTU=" + std::to_wstring(frame)));
            } else if (frame > cfgAdapter->mtu) {
                out.push_back(makeDiag(L"分片与 MTU", 2,
                    L"当前网卡 MTU=" + std::to_wstring(cfgAdapter->mtu) +
                        L"，分片和协议头合计 " + std::to_wstring(frame) + L" 字节，超过 MTU。",
                    L"在设置页调小分片，或在链路两端网卡属性中开启巨型帧。",
                    detail + L" 网卡=" + cfgAdapter->name));
            } else {
                out.push_back(makeDiag(L"分片与 MTU", 0,
                    L"当前网卡 MTU=" + std::to_wstring(cfgAdapter->mtu) +
                        L"，分片和协议头合计 " + std::to_wstring(frame) + L" 字节。",
                    L"无需操作。", detail));
            }
        } else
            out.push_back(makeDiag(L"分片与 MTU", 0, L"分片大小在合理范围。", L"无需操作。", detail));
    }
    // 8. 端口占用
    {
        // 网络诊断需要先初始化 Winsock，否则 socket() 必然失败、端口检查会被误报为 PASS。
        WSADATA wsaData{};
        bool wsaOk = ::WSAStartup(MAKEWORD(2, 2), &wsaData) == 0;
        int port = cfg.isSender() ? cfg.port : cfg.listenPort;
        int bindError = 0;
        SOCKET s = wsaOk ? ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP) : INVALID_SOCKET;
        if (s != INVALID_SOCKET) {
            sockaddr_in addr{};
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = htonl(INADDR_ANY);
            addr.sin_port = htons(static_cast<u_short>(port));
            const int exclusive = 1;
            if (::setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive),
                             sizeof(exclusive)) == SOCKET_ERROR ||
                ::bind(s, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR)
                bindError = ::WSAGetLastError();
            ::closesocket(s);
        }
        if (wsaOk) ::WSACleanup();
        if (!wsaOk || s == INVALID_SOCKET) {
            out.push_back(makeDiag(L"端口占用", 1,
                L"无法创建测试套接字，端口占用未能检查（此前会误报通过）。",
                L"确认 Winsock 正常（WSAStartup 成功）；必要时重启后重试。",
                L"WSAStartup=" + std::wstring(wsaOk ? L"成功" : L"失败") +
                L" 端口=" + std::to_wstring(port)));
        } else if (bindError)
            out.push_back(makeDiag(L"端口占用", 2,
                L"UDP 端口 " + std::to_wstring(port) +
                    (bindError == WSAEADDRINUSE ? L" 已被占用。" : L" 无法独占绑定。"),
                L"检查所填端口是否被占用或保留，或在收发两端改用同一个可用端口。",
                L"端口=" + std::to_wstring(port) + L"，Winsock 错误码=" + std::to_wstring(bindError)));
        else
            out.push_back(makeDiag(L"端口占用", 0, L"UDP 端口 " + std::to_wstring(port) + L" 可以绑定。",
                L"无需操作。"));
    }
    // 9. 对端可达
    {
        if (cfg.isSender() && cfg.activeProtocol() == "udp") {
            if (!isValidIpv4(cfg.targetIp) || cfg.targetIp == "0.0.0.0")
                out.push_back(makeDiag(L"对端可达", 2, L"对端 IP 不是合法 IPv4。",
                    L"到设置页填写正确的对端 IP，例如 192.168.1.20。", L"当前值=" + utf8ToWide(cfg.targetIp)));
            else {
                // UDP 无连接，用 ping（ICMP）做粗略可达性判断
                HANDLE ping = nullptr; // 通过系统 ping 不可调用外部程序；用原始 socket 不可靠，标记为提示
                (void)ping;
                out.push_back(makeDiag(L"对端可达", 1, L"对端 IP 格式正确，但 UDP 无连接，无法从本机确认是否在线。",
                    L"在接收端点击“开始接收”，然后观察运行页是否出现画面。",
                    L"对端 IP=" + utf8ToWide(cfg.targetIp)));
            }
        } else if (cfg.isSender()) {
            if (!cfg.targetMac.empty() && !isValidMac(cfg.targetMac))
                out.push_back(makeDiag(L"对端 MAC", 2, L"目标 MAC 格式不对，应为 XX:XX:XX:XX:XX:XX。",
                    L"到设置页重新填写，或留空让程序自动 ARP 解析。", L"当前值=" + utf8ToWide(cfg.targetMac)));
            else
                out.push_back(makeDiag(L"对端 MAC", 0,
                    cfg.targetMac.empty() ? L"未填 MAC，程序将自动 ARP 解析。" : L"目标 MAC 格式正确。",
                    L"确保网线直连且对端已开机。"));
        } else {
            out.push_back(makeDiag(L"对端可达", 1, L"本机无法通过监听配置判断发送端是否在线。",
                L"确认发送端已启动且协议/端口一致。"));
        }
    }
    // 10. 共享内存 ABI
    {
        HANDLE h = ::OpenFileMappingW(FILE_MAP_READ, FALSE, L"Local\\LanStreamFrame_v1");
        if (!h)
            out.push_back(makeDiag(L"共享内存", 1, L"当前没有接收端创建共享内存。",
                L"在本机启动接收端并收到画面后重新检查。",
                L"名称=Local\\LanStreamFrame_v1"));
        else {
            void* p = ::MapViewOfFile(h, FILE_MAP_READ, 0, 0, sizeof(ether_stream::ShmHeader));
            if (!p) {
                out.push_back(makeDiag(L"共享内存", 2, L"共享内存存在但无法映射读取。",
                    L"关闭所有接收端与 AI 程序后重试。"));
            } else {
                auto* hdr = static_cast<ether_stream::ShmHeader*>(p);
                if (hdr->magic == ether_stream::kShmMagic && hdr->width > 0 && hdr->height > 0)
                    out.push_back(makeDiag(L"共享内存", 0, L"共享内存布局有效：" +
                        std::to_wstring(hdr->width) + L"x" + std::to_wstring(hdr->height) + L" BGRA。",
                        L"无需操作。"));
                else
                    out.push_back(makeDiag(L"共享内存", 2, L"共享内存头部无法识别，可能是版本不匹配。",
                        L"关闭所有接收端与 AI 程序后重试；确保两端使用同一版本。"));
                ::UnmapViewOfFile(p);
            }
            ::CloseHandle(h);
        }
    }
    // 11. 两端协议/端口一致性（提示）
    out.push_back(makeDiag(L"两端协议与端口", 1,
        L"本端协议=" + utf8ToWide(cfg.activeProtocol()) +
        L"，端口=" + std::to_wstring(cfg.isSender() ? cfg.port : cfg.listenPort) +
        L"。程序无法读取对端配置，请手动确认。",
        L"在另一台电脑的设置页核对协议、端口、分片大小是否一致。"));

    for (auto& d : out) {
        bool needed = true;
        if (d.name == L"NDI 6 Runtime") {
            needed = ndi;
            d.purpose = L"检查 Windows 能否加载 NDI 收发所需的运行库。";
        } else if (d.name == L"NDI 源") {
            needed = ndi && !cfg.isSender();
            d.purpose = L"检查 NDI 接收端是否保存了画面源。源是否在线可在运行页搜索确认。";
        } else if (d.name == L"管理员权限" || d.name == L"Npcap 驱动与服务") {
            needed = ether;
            d.purpose = d.name == L"管理员权限" ? L"检查是否有权使用 ETHER 原始网卡收发。"
                                                : L"检查 ETHER 抓包所需的 Npcap 驱动和服务。";
        } else if (d.name == L"配置文件" || d.name == L"角色") {
            d.purpose = d.name == L"角色" ? L"检查这台电脑设为发送端还是接收端。" : L"检查程序能否读取本机保存的设置。";
        } else if (d.name == L"网卡选择" || d.name == L"网卡链路") {
            needed = !ndi;
            d.purpose = L"确认 LanStream 配置的网卡可用。NDI 的网络接口由运行库管理。";
        } else if (d.name == L"分片与 MTU") {
            needed = !ndi && !cfg.udpDxjp && !cfg.udpRawChunked;
            d.purpose = L"检查常规发送的分片能否放进网卡允许的数据包。";
        } else if (d.name == L"端口占用") {
            needed = !ndi && !cfg.isSender() && proto != "ether";
            d.purpose = L"检查本机 UDP 接收端能否绑定监听端口。";
        } else if (d.name == L"共享内存") {
            needed = !cfg.isSender();
            d.purpose = L"检查运行中的 LanStream 接收端是否发布了可读取的预览画面。";
        } else {
            needed = !ndi;
            d.purpose = L"核对网络目标或两端配置。是否能收到画面以实际预览为准。";
        }
        if (!needed) {
            d.status = 3;
            if (d.name != L"NDI 6 Runtime" && d.name != L"Npcap 驱动与服务") {
                d.why = L"这项检查不影响当前模式。";
                d.next = L"当前无需处理。切换模式后可重新检查。";
                d.detail.clear();
            } else {
                d.next = L"当前无需安装。切换到需要此组件的模式时可使用下方下载入口。";
            }
        }
    }
}

std::vector<DiagResult> runDiagnostics(const ConfigData& cfg, const IniStore& ini) {
    std::vector<DiagResult> out;
    refreshDiagnostics(out, cfg, ini);
    return out;
}

// ---------- 引擎进程 ----------
void EngineProcess::closeHandles() {
    // Job 先关：KILL_ON_JOB_CLOSE 会结束仍挂在 Job 上的引擎；再关进程/线程句柄。
    if (hJob_) { ::CloseHandle(hJob_); hJob_ = nullptr; }
    // 进程可能已自然退出但句柄仍在；统一在此关闭，避免重复启动/析构时泄漏。
    if (hProc_) { automation::cleanupChildIo(hProc_,pid_); ::CloseHandle(hProc_); hProc_ = nullptr; }
    if (hThread_) { ::CloseHandle(hThread_); hThread_ = nullptr; }
    pid_ = 0;
    startTick_ = 0;
}

EngineProcess::~EngineProcess() {
    // 进程仍在运行时先尝试温和停止；无论是否已退出，都要关闭残留句柄。
    if (running()) {
        AppError ignore;
        stop(ignore);
    }
    closeHandles();
}

std::wstring EngineProcess::logPath() const { return logPath_; }

DWORD EngineProcess::exitCode() const {
    if (!hProc_) return exitCode_;
    DWORD c = 0;
    if (::GetExitCodeProcess(hProc_, &c) && c != STILL_ACTIVE) return c;
    return exitCode_;
}

bool EngineProcess::running() const {
    if (!hProc_) return false;
    return ::WaitForSingleObject(hProc_, 0) == WAIT_TIMEOUT;
}

bool EngineProcess::hasExited(DWORD* code) const {
    if (!hProc_) return false;
    DWORD c = 0;
    if (!::GetExitCodeProcess(hProc_, &c)) return false;
    if (c == STILL_ACTIVE) return false;
    if (code) *code = c;
    return true;
}

unsigned long long EngineProcess::runSeconds() const {
    if (!startTick_) return 0;
    return (::GetTickCount64() - startTick_) / 1000;
}

bool EngineProcess::start(const std::wstring& role, const std::wstring& configPath, AppError& err) {
    if (running()) {
        err.what = L"引擎已经在运行";
        err.why = L"点击开始前需要先停止当前任务。";
        err.next = L"先点击停止，再重新启动。";
        err.code = L"ENGINE_RUNNING";
        return false;
    }
    // 进程可能已自然退出但句柄残留；启动新任务前先彻底清理旧句柄。
    closeHandles();
    // 单 exe 自派生：用自身绝对路径作为引擎，命令行带 --engine/--config。
    // 不再依赖同目录 sender.exe / receiver.exe。
    wchar_t selfBuf[MAX_PATH]{};
    DWORD selfLen = ::GetModuleFileNameW(nullptr, selfBuf, MAX_PATH);
    if (selfLen == 0 || selfLen >= MAX_PATH) {
        err = makeWin32Error(L"获取程序路径", ::GetLastError(), L"重启程序后重试。");
        return false;
    }
    std::wstring exe(selfBuf, selfLen);
    if (::GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        err.what = L"找不到程序文件";
        err.why = L"文件不存在：" + exe + L"。";
        err.next = L"确认 LanStream.exe 完整、未被移动或杀毒软件隔离。";
        err.detail = L"程序路径=" + exe;
        err.code = L"ENGINE_MISSING";
        return false;
    }
    if (::GetFileAttributesW(configPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        err.what = L"找不到配置文件";
        err.why = L"路径：" + configPath;
        err.next = L"先运行一次向导生成配置。";
        err.code = L"CFG_MISSING";
        return false;
    }
    std::wstring logDir = exeDir() + L"logs";
    if (!::CreateDirectoryW(logDir.c_str(), nullptr)) {
        DWORD rc = ::GetLastError();
        if (rc != ERROR_ALREADY_EXISTS) {
            err = makeWin32Error(L"创建日志目录", rc, L"检查程序目录写入权限后重试。");
            return false;
        }
    }
    SYSTEMTIME st{};
    ::GetLocalTime(&st);
    wchar_t logName[80]{};
    swprintf_s(logName, L"%s-%04d%02d%02d-%02d%02d%02d.log",
               role.c_str(),
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    logPath_ = logDir + L"\\" + logName;

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE hOut = ::CreateFileW(logPath_.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                &sa, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hOut == INVALID_HANDLE_VALUE) {
        err = makeWin32Error(L"打开日志文件", ::GetLastError(), L"检查 logs 目录写入权限后重试。");
        logPath_.clear();
        return false;
    }

    const std::wstring engineRole = (role == L"sender" || role == L"receiver" || role == L"screenshot") ? role : L"sender";
    // 用自身绝对路径自派生：同 exe、不同 --engine，进程隔离/Job/日志完全保留。
    std::wstring cmd = L"\"" + exe + L"\" --engine " + engineRole +
                       L" --config \"" + configPath + L"\"";
    std::vector<wchar_t> mutableCmd(cmd.begin(), cmd.end());
    mutableCmd.push_back(L'\0');
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = hOut;
    si.hStdError = hOut;
    PROCESS_INFORMATION pi{};
    BOOL ok = ::CreateProcessW(exe.c_str(), mutableCmd.data(), nullptr, nullptr, TRUE,
                               CREATE_NO_WINDOW, nullptr, exeDir().c_str(), &si, &pi);
    ::CloseHandle(hOut);
    if (!ok) {
        err = makeWin32Error(L"启动引擎", ::GetLastError(),
                             L"确认引擎文件完整、没有杀毒软件拦截后重试。");
        logPath_.clear();
        return false;
    }
    hProc_ = pi.hProcess;
    hThread_ = pi.hThread;
    pid_ = pi.dwProcessId;
    // GUI 崩溃/被强杀时，Job 句柄随进程关闭，系统一并结束引擎，避免 sender/receiver 残留占端口。
    hJob_ = ::CreateJobObjectW(nullptr, nullptr);
    if (hJob_) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jobInfo{};
        jobInfo.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!::SetInformationJobObject(hJob_, JobObjectExtendedLimitInformation,
                                       &jobInfo, sizeof(jobInfo))) {
            guiLog(L"警告：设置引擎 Job 失败（错误=" + std::to_wstring(::GetLastError()) +
                   L"），GUI 崩溃时引擎可能残留。");
            ::CloseHandle(hJob_); hJob_ = nullptr;
        } else if (!::AssignProcessToJobObject(hJob_, pi.hProcess)) {
            guiLog(L"警告：引擎加入 Job 失败（错误=" + std::to_wstring(::GetLastError()) +
                   L"），GUI 崩溃时引擎可能残留。");
            ::CloseHandle(hJob_); hJob_ = nullptr;
        }
    } else {
        guiLog(L"警告：创建引擎 Job 失败（错误=" + std::to_wstring(::GetLastError()) +
               L"），GUI 崩溃时引擎可能残留。");
    }
    exitCode_ = 0;
    startTick_ = ::GetTickCount64();
    fps_ = -1.0;
    captureCounters_ = {};
    lowFps_ = false;
    lines_.clear();
    logReadSize_ = -1;
    guiLog(L"启动引擎 role=" + role + L" pid=" + std::to_wstring(pid_));
    return true;
}

bool EngineProcess::stop(AppError& err) {
    if (!hProc_) return true;
    DWORD pid = pid_;  // closeHandles 会归零 pid_，先保存用于错误提示与日志。
    DWORD code = 0;
    ::GetExitCodeProcess(hProc_, &code);
    if (code != STILL_ACTIVE) {
        exitCode_ = code;
        closeHandles();
        return true;
    }
    // Terminating a GPU-sharing client can invalidate the publisher's
    // cross-process fences. Let the engine retire the last copy first.
    wchar_t name[80]{};
    swprintf_s(name,L"Local\\LanStream.SurfaceStop.%lu",pid);
    HANDLE signal=OpenEventW(EVENT_MODIFY_STATE,FALSE,name);
    if (signal) {
        // Keep ownership if the engine is still retiring shared GPU work.
        // A retry must never start a second reader over a live consumer.
        const bool retired=SetEvent(signal) && WaitForSingleObject(hProc_,2000)==WAIT_OBJECT_0;
        CloseHandle(signal);
        if (!retired) {
            err.what=L"画面采集仍在停止";
            err.why=L"发射引擎尚未释放图形资源。";
            err.next=L"请稍等片刻，再次停止发射后再切换。";
            err.detail=L"PID="+std::to_wstring(pid);
            err.code=L"SURFACE_STOP_PENDING";
            return false;
        }
    } else {
        ::TerminateProcess(hProc_, 1);
        ::WaitForSingleObject(hProc_, 1000);
    }
    ::GetExitCodeProcess(hProc_, &code);
    bool stopped = code != STILL_ACTIVE;
    // 用户主动停止不是崩溃：TerminateProcess 的退出码不应显示为异常。
    if (stopped) exitCode_ = 0;
    closeHandles();
    if (!stopped) {
        err.what = L"停止引擎超时";
        err.why = L"进程 " + std::to_wstring(pid) + L" 在 1 秒内没有退出。";
        err.next = L"打开任务管理器结束 LanStream.exe 引擎进程，然后重新启动程序。";
        err.detail = L"PID=" + std::to_wstring(pid);
        err.code = L"ENGINE_STOP_TIMEOUT";
        return false;
    }
    guiLog(L"停止引擎 pid=" + std::to_wstring(pid));
    return true;
}

void EngineProcess::clearLog() {
    lines_.clear();
    logReadSize_ = -1;
    if (!logPath_.empty()) {
        // CREATE_ALWAYS 重建而非 TRUNCATE_EXISTING，避免旧文件长度留下 NUL 空洞。
        HANDLE h = ::CreateFileW(logPath_.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) ::CloseHandle(h);
    }
}

void EngineProcess::refreshLog() {
    if (logPath_.empty()) return;
    std::ifstream f(logPath_, std::ios::binary);
    if (!f) return;
    // 只读取末尾 64KB：日志可能持续增长，每次全量读取会阻塞 UI 线程。
    constexpr std::streamoff kTail = 64 * 1024;
    f.seekg(0, std::ios::end);
    std::streamoff size = f.tellg();
    if (size < 0 || size == logReadSize_) return;
    if (size == 0) {
        lines_.clear();
        fps_ = -1.0;
        captureCounters_ = {};
        lowFps_ = false;
        logReadSize_ = 0;
        return;
    }
    std::streamoff start = size > kTail ? size - kTail : 0;
    f.seekg(start, std::ios::beg);
    std::string raw(static_cast<size_t>(size - start), '\0');
    f.read(raw.data(), static_cast<std::streamsize>(raw.size()));
    raw.resize(static_cast<size_t>(f.gcount()));
    logReadSize_ = start + static_cast<std::streamoff>(raw.size());
    if (start > 0) {
        // 丢弃被截断的第一行（可能不完整）。
        size_t nl = raw.find('\n');
        if (nl != std::string::npos) raw.erase(0, nl + 1);
        else raw.clear();
    }
    std::vector<std::wstring> all;
    size_t pos = 0;
    while (pos < raw.size()) {
        size_t e = raw.find('\n', pos);
        if (e == std::string::npos) break; // 引擎可能正写入最后一行。
        std::string line = raw.substr(pos, e - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        // 跳过清空/轮转残留的 NUL 空洞与空行，避免 UI 显示乱码或空白行。
        if (line.find('\0') != std::string::npos) {
            size_t nul = line.find('\0');
            line = line.substr(0, nul);
        }
        if (!line.empty()) all.push_back(utf8ToWide(line));
        pos = e + 1;
    }
    if (all.size() > 200) lines_.assign(all.end() - 200, all.end());
    else lines_ = all;
    fps_ = -1.0;
    captureCounters_ = {};
    lowFps_ = false;
    for (const std::wstring& line : lines_) {
        captureCounters_.update(line);
        // [统计] FPS=238.0 ... 或 [统计] fps=58.0 ...
        size_t p = line.find(L"FPS=");
        if (p == std::wstring::npos) p = line.find(L"fps=");
        if (p != std::wstring::npos) {
            p += 4;
            size_t e = p;
            while (e < line.size() && (iswdigit(line[e]) || line[e] == L'.')) ++e;
            if (e > p) { fps_ = _wtof(line.substr(p, e - p).c_str()); }
        }
        // 与引擎实际日志文案对齐（sender.cpp:1061/1107/1517），原文案“源端画面静止/
        // 源端没有新帧”在真实日志中不存在，导致黄色提示条永不出现。
        if (line.find(L"桌面静止") != std::wstring::npos ||
            line.find(L"画面静止") != std::wstring::npos ||
            line.find(L"采集间隔较长") != std::wstring::npos)
            lowFps_ = true;
        if (line.find(L"画面恢复") != std::wstring::npos ||
            line.find(L"采集帧率已恢复") != std::wstring::npos) lowFps_ = false;
    }
}

// ---------- 共享内存预览 ----------
void Preview::closeMapping() {
    if (view_) { ::UnmapViewOfFile(view_); view_ = nullptr; }
    if (hMap_) { ::CloseHandle(hMap_); hMap_ = nullptr; }
    viewSize_ = 0;
    mappedW_ = 0;
    mappedH_ = 0;
}

void Preview::reset() {
    closeMapping();
    bitmap_.Reset();
    width_ = 0;
    height_ = 0;
    lastFrameTime_ = 0;
    statusW_ = 0;
    statusH_ = 0;
    statusWaiting_ = false;
    status_ = L"等待接收端启动共享内存";
}

void Preview::tick(ID2D1RenderTarget* rt, ID2D1Factory* factory) {
    DWORD now = ::GetTickCount();
    if (now - lastTick_ < 33) return;  // 30fps
    lastTick_ = now;

    // 句柄/视图跨帧缓存：接收端存活期间只打开一次映射。
    // 尺寸或布局变化时关闭旧映射再重开；任何失败路径都关闭旧映射。
    bool reopened = false;
    for (;;) {
        if (!hMap_) {
            hMap_ = ::OpenFileMappingW(FILE_MAP_READ, FALSE, L"Local\\LanStreamFrame_v1");
            if (!hMap_) {
                status_ = L"等待接收端启动共享内存";
                bitmap_.Reset();
                closeMapping();
                return;
            }
        }
        if (!view_) {
            // 首帧先映射头部读取尺寸，再按实际尺寸映射整个视图。
            void* p = ::MapViewOfFile(hMap_, FILE_MAP_READ, 0, 0, sizeof(ether_stream::ShmHeader));
            if (!p) {
                status_ = L"共享内存无法读取";
                closeMapping();
                return;
            }
            auto* hdr = static_cast<ether_stream::ShmHeader*>(p);
            if (hdr->magic != ether_stream::kShmMagic || hdr->width <= 0 || hdr->height <= 0 ||
                hdr->width > 8192 || hdr->height > 8192) {
                status_ = L"共享内存布局无效或版本不匹配";
                ::UnmapViewOfFile(p);
                closeMapping();
                return;
            }
            int w = hdr->width, ht = hdr->height;
            unsigned long long expectedStride = static_cast<unsigned long long>(w) * ht * 4ULL;
            if (hdr->channels != 4 || expectedStride > 0xFFFFFFFFULL ||
                hdr->slot_stride != static_cast<unsigned long long>(expectedStride)) {
                wchar_t buf[160]{};
                swprintf_s(buf, L"共享内存步长异常：通道=%d 步长=%u 期望=%llu",
                           hdr->channels, hdr->slot_stride, expectedStride);
                status_ = buf;
                ::UnmapViewOfFile(p);
                closeMapping();
                return;
            }
            size_t total = ether_stream::shm_total_size(w, ht);
            ::UnmapViewOfFile(p);
            view_ = static_cast<unsigned char*>(::MapViewOfFile(hMap_, FILE_MAP_READ, 0, 0, total));
            if (!view_) {
                status_ = L"共享内存映射失败";
                closeMapping();
                return;
            }
            viewSize_ = total;
            mappedW_ = w;
            mappedH_ = ht;
        }

        auto* hdr = reinterpret_cast<ether_stream::ShmHeader*>(view_);
        int w = hdr->width, ht = hdr->height;
        unsigned long long expectedStride = static_cast<unsigned long long>(w) * ht * 4ULL;
        bool bad = hdr->magic != ether_stream::kShmMagic || w <= 0 || ht <= 0 ||
                   w > 8192 || ht > 8192 || hdr->channels != 4 ||
                   expectedStride > 0xFFFFFFFFULL ||
                   hdr->slot_stride != static_cast<unsigned long long>(expectedStride) ||
                   w != mappedW_ || ht != mappedH_;
        if (bad) {
            // 接收端可能已按新尺寸重建共享内存：只重开一次，避免无效循环。
            if (!reopened) {
                closeMapping();
                reopened = true;
                continue;
            }
            status_ = L"共享内存布局无效或版本不匹配";
            bitmap_.Reset();
            closeMapping();
            return;
        }
        (void)viewSize_;  // 尺寸已由 mappedW_/mappedH_ 表示，保留字段便于诊断扩展

        int idx = hdr->write_index;
        ::MemoryBarrier();
        const unsigned long long frameTime = hdr->timestamp_ns;
        if (idx < 0 || idx >= ether_stream::kShmSlots || frameTime == 0) return;
        // UDP 裸帧、分片帧与 ETHER 可以复用帧序号，接收端发布时间按帧更新。
        if (frameTime == lastFrameTime_ && bitmap_) {
            // 等待帧时仅分辨率变化才重建状态串，避免每帧分配（见 AGENTS.md）。
            if (statusW_ != w || statusH_ != ht || !statusWaiting_) {
                status_ = L"已连接 · " + std::to_wstring(w) + L"x" + std::to_wstring(ht) + L" · 等待新帧";
                statusW_ = w; statusH_ = ht; statusWaiting_ = true;
            }
            return;  // 缓存视图保持映射，不重复 OpenFileMapping/MapViewOfFile
        }
        unsigned char* slot = ether_stream::shm_slot(view_, idx);
        // CopyFromMemory 第三参数是“每行字节数”，不是整槽大小。
        // hdr->slot_stride = w*h*4（整槽字节数），直接传入会让 D2D 按 320 倍行宽
        // 越界读取源像素，触发 0xC0000005。行宽必须单独用 w*4 计算。
        UINT rowStride = static_cast<UINT32>(w) * 4u;
        // 复用位图：仅尺寸变化时重建。热路径禁止每帧 COM/堆分配（见 AGENTS.md）。
        // CopyFromMemory 失败时回退到重建，避免显示半帧。
        if (bitmap_ && width_ == w && height_ == ht) {
            HRESULT hrCopy = bitmap_->CopyFromMemory(nullptr, slot, rowStride);
            if (SUCCEEDED(hrCopy)) {
                lastFrameTime_ = frameTime;
                if (statusWaiting_ || statusW_ != w || statusH_ != ht) {
                    status_ = L"已连接 · " + std::to_wstring(w) + L"x" + std::to_wstring(ht);
                    statusW_ = w; statusH_ = ht; statusWaiting_ = false;
                }
            } else {
                wchar_t cbuf[16]{};
                swprintf_s(cbuf, L"0x%08X", static_cast<unsigned>(hrCopy));
                status_ = L"预览位图拷贝失败 HRESULT=" + std::wstring(cbuf);
                // 拷贝失败即丢弃旧位图，下一帧走重建路径，避免显示半帧。
                bitmap_.Reset();
                width_ = 0;
                height_ = 0;
            }
            return;
        }
        D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE));
        ComPtr<ID2D1Bitmap> bmp;
        HRESULT hr = rt->CreateBitmap(D2D1::SizeU(static_cast<UINT32>(w), static_cast<UINT32>(ht)),
                                      props, &bmp);
        if (SUCCEEDED(hr)) {
            hr = bmp->CopyFromMemory(nullptr, slot, rowStride);
        }
        if (SUCCEEDED(hr)) {
            bitmap_ = bmp;
            width_ = w; height_ = ht;
            lastFrameTime_ = frameTime;
            status_ = L"已连接 · " + std::to_wstring(w) + L"x" + std::to_wstring(ht);
            statusW_ = w; statusH_ = ht; statusWaiting_ = false;
        } else {
            wchar_t code[16]{};
            swprintf_s(code, L"0x%08X", static_cast<unsigned>(hr));
            status_ = L"预览位图创建失败 HRESULT=" + std::wstring(code);
        }
        (void)factory;
        return;
    }
}
