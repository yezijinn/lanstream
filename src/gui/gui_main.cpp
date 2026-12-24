// gui_main.cpp - LanStream 桌面端 GUI：Win32 窗口 + Direct2D/DirectWrite 自绘
#include "gui.h"
#include "../common/release_version.h"
#include "../automation/automation.h"
#include "../automation/desktop_jobs.h"

#include <commdlg.h>
#include "desktop_screenshot.h"
#include "../common/protocol.h"
#include "../common/jpeg_quality.h"
#include "../common/ndi_receive.h"
#include "update_check.h"

#include <d2d1.h>
#include <dwrite.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <map>
#include <memory>
#include <string_view>
#include <future>

using Microsoft::WRL::ComPtr;

extern "C" int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int);

// ---------- 颜色（暗夜主题，唯一暗色；无浅色控件、无主题切换） ----------
// D2D1::ColorF(0xRRGGBB) 顺序为 RGB；r/g/b 成员归一化，hover 只能整体调暗。
// 完整 token 表与对比度见 docs/桌面端界面设计.md 与 06-dark-theme.md。
static const D2D1_COLOR_F C_CANVAS   = D2D1::ColorF(0x141B25); // 画布
static const D2D1_COLOR_F C_SURFACE  = D2D1::ColorF(0x1D2633); // 卡片 / 顶栏
static const D2D1_COLOR_F C_SURFACE2 = D2D1::ColorF(0x273344); // 次级卡片 / 未选中页签
static const D2D1_COLOR_F C_INPUT    = D2D1::ColorF(0x121A24); // 输入框
static const D2D1_COLOR_F C_LOG_BG   = D2D1::ColorF(0x111925); // 日志背景
static const D2D1_COLOR_F C_BORDER   = D2D1::ColorF(0x3A4658); // 边框 / 滚动条轨道
static const D2D1_COLOR_F C_SELECT   = D2D1::ColorF(0x20384F); // 选中行 / 选中页签底
static const D2D1_COLOR_F C_DISABLED = D2D1::ColorF(0x2A3441); // 禁用填充
static const D2D1_COLOR_F C_TEXT     = D2D1::ColorF(0xE8EEF6); // 正文
static const D2D1_COLOR_F C_TEXT2    = D2D1::ColorF(0xA6B4C8); // 次级文字 / 日志
static const D2D1_COLOR_F C_TEXTDIM  = D2D1::ColorF(0x8A99AE); // 占位 / 禁用文字
static const D2D1_COLOR_F C_ONACC    = D2D1::ColorF(0xF5F8FC); // 强调底色上的文字
static const D2D1_COLOR_F C_PRIMARY  = D2D1::ColorF(0x2066C9); // 主色
static const D2D1_COLOR_F C_PRIMARY_TEXT = D2D1::ColorF(0x6CB6F2); // 暗底上的主色文字（对比度 ≥4.5）
static const D2D1_COLOR_F C_SUCCESS  = D2D1::ColorF(0x1C8053); // 成功
static const D2D1_COLOR_F C_WARNING  = D2D1::ColorF(0xF2BC5C); // 警告（文字，亮色）
static const D2D1_COLOR_F C_DANGER   = D2D1::ColorF(0xBB3B33); // 危险
static const D2D1_COLOR_F C_INFO     = D2D1::ColorF(0x1E6AAB); // 信息
static const D2D1_COLOR_F C_WARNBG   = D2D1::ColorF(0x3A2E19); // 黄条背景
static const D2D1_COLOR_F C_SHADOW   = D2D1::ColorF(0x000000, 0.45f); // 卡片阴影
// hover：统一调暗（D2D1::ColorF 成员按 0xRRGGBB 取反），不用浅色叠加。
static const D2D1_COLOR_F C_HOVER_PRIMARY = D2D1::ColorF(0x1B56AA);
static const D2D1_COLOR_F C_HOVER_SUCCESS = D2D1::ColorF(0x176C46);
static const D2D1_COLOR_F C_HOVER_DANGER  = D2D1::ColorF(0x9E322B);
static const D2D1_COLOR_F C_HOVER_INFO    = D2D1::ColorF(0x195A91);
static const D2D1_COLOR_F C_HOVER_SEC     = D2D1::ColorF(0x212B39);
// 状态文字的亮色变体，保证在深色背景上可读。
static const D2D1_COLOR_F C_SUCCESS_TEXT = D2D1::ColorF(0x59D69A);
static const D2D1_COLOR_F C_WARNING_TEXT = D2D1::ColorF(0xF2BC5C);
static const D2D1_COLOR_F C_DANGER_TEXT  = D2D1::ColorF(0xFF8179);
static const D2D1_COLOR_F C_INFO_TEXT    = D2D1::ColorF(0x6CB6F2);

// ---------- 控件 ----------
enum class Kind { Button, Tab, Input, ListItem, Icon, Link };
struct Region {
    D2D_RECT_F r{};
    int id = -1;
    Kind kind = Kind::Button;
    bool enabled = true;
    bool selected = false;
};
struct InputBox {
    int id = 0;
    D2D_RECT_F r{};
};
struct FieldDef {
    int id;
    const wchar_t* label;
    const wchar_t* unit;
    int min;
    int max;
};

// 设置字段 ID
enum {
    F_ROLE = 1, F_PROTOCOL, F_ADAPTER, F_TARGET_IP, F_TARGET_MAC,
    F_SENDER_PORT, F_CROP, F_FPS, F_QUALITY, F_PAYLOAD, F_UDP_RAW,
    F_LISTEN_PORT, F_FWD_IP, F_FWD_PORT
};
// 向导字段 ID（与设置字段分开，避免共用 text 映射）
enum { W_ROLE = 100, W_PROTOCOL, W_ADAPTER, W_PEER_IP, W_PEER_MAC, W_LISTEN };
enum { F_SHOT_DIR = 150, F_SHOT_INTERVAL };
enum {
    F_AUTO_HOST = 620, F_AUTO_PORT, F_AUTO_TOKEN, F_AUTO_SRV_PORT, F_AUTO_SRV_TOKEN,
    F_AUTO_IMAGE
};

// 控件命令 ID
enum {
    CMD_TAB_RUN = 100, CMD_TAB_DIAG, CMD_TAB_SET,
    CMD_START, CMD_OPEN_LOGDIR, CMD_CLEAR_LOG, CMD_COPY_LOG, CMD_REFRESH_DIAG,
    CMD_REFRESH_LOG, CMD_OPEN_LOGFILE,
    CMD_SAVE, CMD_WIZARD, CMD_OPEN_CFGDIR, CMD_ABOUT, CMD_COPY_DIAG,
    CMD_WIZ_NEXT, CMD_WIZ_BACK, CMD_WIZ_SAVE, CMD_WIZ_CANCEL,
    CMD_CLOSE_ERROR, CMD_COPY_ERROR, CMD_CLOSE_INFO,
    CMD_TUTORIAL = 200, CMD_TUTORIAL_CLOSE, CMD_TUTORIAL_TOPIC,
    CMD_NPCAP_DOWNLOAD = 220, CMD_NPCAP_BACKUP, CMD_CHECK_UPDATE, CMD_UPDATE_OPEN,
    CMD_YUNMENG_METHOD = 230, CMD_NDI_TUTORIAL_METHOD = 234,
    CMD_NDI_DOWNLOAD = 238, CMD_NDI_BACKUP,
    CMD_DIAG_ITEM_BASE = 300, CMD_ROLE_SENDER = 400, CMD_ROLE_RECEIVER,
    CMD_PROTO_ETHER, CMD_PROTO_UDP, CMD_WIZ_PHONE,
    // 网卡行用 CMD_WIZ_ADAPTER+i；旧值 119 与 CMD_CLOSE_ERROR/COPY/CLOSE_INFO
    // 连续，第 2/3/4 行会被这些 case 吞掉。移到独立区段避免 ID 冲突。
    CMD_LOG_SCROLL = 405,   // 日志横向滚动条（拖动）
    CMD_HZBOX = 458, CMD_AUTHOR, CMD_PHONE_DXJP = 460, CMD_PHONE_OBS, CMD_PHONE_STANDARD,
    CMD_NDI,
    CMD_NDI_RECEIVE = 470, CMD_NDI_SEARCH, CMD_NDI_PREV, CMD_NDI_NEXT,
    CMD_NDI_OBS, CMD_NDI_LSTR, CMD_NDI_PREVIEW,
    CMD_SHOT_TAB = 480, CMD_SHOT_SENDER, CMD_SHOT_RECEIVER, CMD_SHOT_INPUT, CMD_SHOT_SAVE, CMD_SHOT_START,
    CMD_SHOT_OPEN_DIR,
    CMD_WIZ_ADAPTER = 500,
CMD_TAB_AUTO = 600, CMD_AUTO_CONNECT, CMD_AUTO_DISCONNECT,
CMD_AUTO_SERVER_START, CMD_AUTO_SERVER_STOP, CMD_AUTO_SAVE, CMD_AUTO_BROWSE,
CMD_AUTO_TARGET_OPEN, CMD_AUTO_TARGET_CLOSE,
CMD_AUTO_MOTION_STATIC, CMD_AUTO_MOTION_JUMP, CMD_AUTO_MOTION_DRIFT,
CMD_AUTO_MOTION_RUN, CMD_AUTO_MOTION_FLY,
CMD_AUTO_CALIBRATE, CMD_AUTO_TUNE_START, CMD_AUTO_TUNE_STOP,
CMD_GPU_BOOST, CMD_GPU_FLUSH, CMD_MATRIX, CMD_MATRIX_STOP, CMD_ASSESS, CMD_ADAPTIVE, CMD_RATE_PLAN, CMD_AUTO_MOUSE_SCAN, CMD_AUTO_MOUSE_CONNECT, CMD_AUTO_MOUSE_DISCONNECT, CMD_AUTO_MOUSE_TEST, CMD_KM, CMD_BENCH, CMD_RELEASE_CHECK, CMD_RATE, CMD_MODES, CMD_KM_TUNE, CMD_HELP_AUTO, CMD_HELP_PREV, CMD_HELP_NEXT, CMD_AGENT_COPY, CMD_JPEG_DETAIL, CMD_DXJP_SIZE, CMD_JPEG_RESTART,
    CMD_DXJP_DESKTOP, CMD_DXJP_WGC, CMD_DXJP_FINE
};

static FieldDef g_fields[] = {
    {F_ROLE, L"角色", L"", 0, 0},
    {F_PROTOCOL, L"协议", L"", 0, 0},
    {F_ADAPTER, L"网卡 GUID", L"可空", 0, 0},
    {F_TARGET_IP, L"目标 IPv4", L"", 0, 0},
    {F_TARGET_MAC, L"目标 MAC", L"", 0, 0},
    {F_SENDER_PORT, L"端口", L"1-65535", 1, 65535},
    // 范围与 sender.cpp kCropMin/kCropMax、kFpsMax、kMaxPayloadMin/kMaxPayloadMax 及界面设计文档一致；
    // GUI 过窄会让向导保存的值被引擎拒绝或无法使用文档化的巨型帧/低帧率配置。
    {F_CROP, L"裁剪宽度", L"16-4096", 16, 4096},
    {F_FPS, L"帧率", L"0-1000", 0, 1000},
    {F_QUALITY, L"质量", L"70-100", ether_stream::kMinimumJpegQuality, 100},
    {F_PAYLOAD, L"分片大小", L"64-9000", 64, 9000},
    {F_UDP_RAW, L"UDP 原始模式", L"0/1", 0, 1},
    {F_LISTEN_PORT, L"监听端口", L"1-65535", 1, 65535},
    {F_FWD_IP, L"UDP 转发 IP", L"可空", 0, 0},
    {F_FWD_PORT, L"转发端口", L"0-65535", 0, 65535},
};

enum class PhoneMode { Standard, Dxjp, Obs, Ndi };

static PhoneMode phoneModeFromConfig(const ConfigData& cfg) {
    if (!cfg.isSender()) return PhoneMode::Standard;
    if (cfg.ndi) return PhoneMode::Ndi;
    if (cfg.senderProtocol != "udp") return PhoneMode::Standard;
    if (cfg.udpDxjp) return PhoneMode::Dxjp;
    if (cfg.udpRaw == 1 && cfg.udpRawChunked) return PhoneMode::Obs;
    return PhoneMode::Standard;
}

static const wchar_t* phoneModeLabel(PhoneMode mode) {
    if (mode == PhoneMode::Ndi) return L"NDI High Bandwidth";
    return mode == PhoneMode::Dxjp ? L"专用 UDP（DXJP）" : L"OBS UDP";
}

static constexpr int kPhoneFields[] = {F_TARGET_IP, F_SENDER_PORT, F_CROP, F_QUALITY, F_FPS};

// ---------- 应用状态 ----------
struct App {
    bool screenshotOnly = false;
    bool shotSender = false, shotReceiver = false, shotInput = false;
    HWND hwnd = nullptr;
    HANDLE hzboxProcess = nullptr;
    DWORD hzboxPid = 0;
    bool hzboxClosePending = false;
    HWND edit = nullptr;
    HFONT editFont = nullptr;
    HBRUSH editBrush = nullptr;
    bool editLayoutDirty = false;
    ComPtr<ID2D1Factory> factory;
    ComPtr<ID2D1HwndRenderTarget> rt;
    ComPtr<IDWriteFactory> dwrite;
    ComPtr<IDWriteTextFormat> fTitle, fHead, fBody, fSmall, fMono;
    ComPtr<ID2D1SolidColorBrush> brush;

    int tab = 0;
    PhoneMode phoneMode = PhoneMode::Standard;
    bool ndiReceivePanel = false;
    bool ndiObs = true;
    std::string ndiSource;
    std::vector<std::string> ndiSources;
    std::future<std::pair<std::string, std::vector<std::string>>> ndiSearch;
    std::wstring ndiSearchStatus;
    int w = 1280, h = 800;
    float sx = 1, sy = 1;
    float fontScale = 1;  // 与字体一致，供 lineText 计算行高，DPI 缩放时不裁字
    std::vector<Region> regions;
    std::map<int, std::wstring> text;
    int focus = -1;
    int pressId = -1;
    int hoverId = -1;
    int selectedDiag = 0;
    int wizardStep = 0;        // 0=不显示，1..4=步骤
    bool newInstall = false;
    bool wizardActive = false;
    std::wstring wizardMsg;
    std::vector<AdapterInfo> wizardAdapters;

    IniStore ini;
    ConfigData cfg;
    EngineProcess engine;
    Preview preview;
    std::unique_ptr<automation::DesktopJobs> jobs;
    automation::Automation automation;

    std::vector<DiagResult> diags;
    unsigned tickCount = 0;
    float logScroll = 0;           // 日志横向滚动偏移（物理像素），不截断任何行
    float logScrollMax = 0;        // 当前最大可滚动宽度
    float logTrackX = 0;           // 滚动条轨道左边界（物理像素）
    float logTrackW = 0;           // 滚动条轨道宽度
    float logThumbW = 0;           // 滚动条滑块宽度
    bool logDragging = false;      // 日志滚动条拖动中
    AppError lastError;
    bool errorModal = false;       // 应用内暗色错误弹窗；不阻塞引擎
    int guidePage = -1;
    bool infoModal = false;        // 应用内暗色说明弹窗（关于）
    std::future<UpdateResult> updateFuture;
    enum class UpdateState { Idle, Checking, UpToDate, Available, NetworkError };
    UpdateState updateState = UpdateState::Idle;
    UpdateResult updateResult;
    ULONGLONG updateHighlightUntil = 0;
    bool silentUpdate = false;
    bool startupChecked = false;
    int tutorialTopic = -1;
    int yunmengMethod = 0;
    int ndiTutorialMethod = 0;
    std::wstring infoTitle;
    std::wstring infoBody;
    std::wstring notice;           // 状态栏临时反馈（保存/复制）
    ULONGLONG noticeUntil = 0;
    bool engineStarted = false;
    bool engineExitHandled = true;
    bool exitCodeKnown = false;
    DWORD lastExitCode = 0;

    static App& instance() { static App a; return a; }
};

static void finishEdit(App& a) {
    a.focus = -1;
    if (a.edit && ::IsWindowVisible(a.edit)) ::ShowWindow(a.edit, SW_HIDE);
}

static void showError(App& a, const AppError& e) {
    if (e.ok()) return;
    finishEdit(a);
    a.lastError = e;
    a.errorModal = true;
    guiLog(L"错误 " + e.text());
    // 应用内暗色弹窗：不阻塞引擎，不切换系统主题，也不会抢走焦点。
    if (a.hwnd) ::InvalidateRect(a.hwnd, nullptr, FALSE);
}

static void showInfo(App& a, const std::wstring& title, const std::wstring& body) {
    finishEdit(a);
    a.guidePage = -1;
    a.infoTitle = title;
    a.infoBody = body;
    a.infoModal = true;
    if (a.hwnd) ::InvalidateRect(a.hwnd, nullptr, FALSE);
}

static void setNotice(App& a, const std::wstring& text, ULONGLONG ms = 2500) {
    a.notice = text;
    a.noticeUntil = ::GetTickCount64() + ms;
    if (a.hwnd) ::InvalidateRect(a.hwnd, nullptr, FALSE);
}

static void recreateFonts(App& a) {
    if (!a.dwrite || a.w <= 0 || a.sx <= 0) return;
    // 非等比缩放时按较小轴缩放，避免高度溢出压边（见 AGENTS.md UI 约定）。
    float s = (a.sy > 0) ? std::min(a.sx, a.sy) : a.sx;
    a.fontScale = s;
    auto mk = [&](ComPtr<IDWriteTextFormat>& f, float size) {
        a.dwrite->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_NORMAL,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size * s, L"zh-CN",
            f.ReleaseAndGetAddressOf());
    };
    mk(a.fTitle, 20); mk(a.fHead, 16); mk(a.fBody, 14);
    mk(a.fSmall, 12); mk(a.fMono, 12);
    HFONT font = ::CreateFontW(-std::max(1, static_cast<int>(std::lround(12 * s))),
        0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
    if (font) {
        if (a.edit) ::SendMessageW(a.edit, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
        if (a.editFont) ::DeleteObject(a.editFont);
        a.editFont = font;
    }
    // fMono 只用于日志：禁止自动换行，避免长行在固定行高内折行叠字。
    if (a.fMono) a.fMono->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
}

// ---------- 绘制辅助 ----------
static D2D_RECT_F RR(float x, float y, float w, float h) {
    return D2D1::RectF(x, y, x + w, y + h);
}
static D2D_RECT_F scaled(App& a, float x, float y, float w, float h) {
    return RR(x * a.sx, y * a.sy, w * a.sx, h * a.sy);
}
static D2D_RECT_F scaled(App& a, int x, int y, int w, int h) {
    return scaled(a, static_cast<float>(x), static_cast<float>(y),
                  static_cast<float>(w), static_cast<float>(h));
}

static bool inside(const D2D_RECT_F& r, float x, float y) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}
static void box(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* b, const D2D_RECT_F& r,
                D2D1_COLOR_F c, float radius = 6) {
    b->SetColor(c);
    if (radius <= 0) rt->FillRectangle(r, b);
    else rt->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), b);
}
static void outline(ID2D1RenderTarget* rt, ID2D1SolidColorBrush* b, const D2D_RECT_F& r,
                    D2D1_COLOR_F c, float width = 1) {
    b->SetColor(c);
    rt->DrawRectangle(r, b, width);
}
static void drawText(ID2D1RenderTarget* rt, IDWriteTextFormat* fmt, ID2D1SolidColorBrush* b,
                     const std::wstring& s, const D2D_RECT_F& r, D2D1_COLOR_F c,
                     DWRITE_TEXT_ALIGNMENT align = DWRITE_TEXT_ALIGNMENT_LEADING,
                     D2D1_DRAW_TEXT_OPTIONS options = D2D1_DRAW_TEXT_OPTIONS_NONE) {
    b->SetColor(c);
    fmt->SetTextAlignment(align);
    fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    rt->DrawText(s.c_str(), static_cast<UINT32>(s.size()), fmt, r, b, options);
}
// 文字坐标按 1280×800 逻辑坐标给出，统一随窗口缩放。
static void lineText(App& a, IDWriteTextFormat* fmt, const std::wstring& s,
                     float x, float y, D2D1_COLOR_F c) {
    float fs = a.fontScale > 0 ? a.fontScale : 1.0f;
    float w = a.w > 0 ? std::max(1.0f, a.w - x * a.sx) : 1200.0f;
    drawText(a.rt.Get(), fmt, a.brush.Get(), s,
             RR(x * a.sx, y * a.sy, w, 22.0f * fs), c);
}

// 注册点击区域
static int reg(App& a, const D2D_RECT_F& r, int id, Kind k = Kind::Button,
               bool enabled = true, bool selected = false) {
    a.regions.push_back({r, id, k, enabled, selected});
    return id;
}


// 强调底色上的文字用 C_ONACC，次级按钮用 C_TEXT；调用方可显式覆盖。
static bool accentBg(D2D1_COLOR_F c) {
    return c.r == C_PRIMARY.r || c.r == C_INFO.r || c.r == C_SUCCESS.r || c.r == C_DANGER.r;
}
static void button(App& a, const D2D_RECT_F& r, const std::wstring& label, int id,
                   D2D1_COLOR_F bg, bool enabled = true, bool selected = false,
                   IDWriteTextFormat* fmt = nullptr) {
    App& ap = a;
    reg(ap, r, id, Kind::Button, enabled, selected);
    D2D1_COLOR_F fill = (enabled || id == CMD_CHECK_UPDATE) ? bg : C_DISABLED;
    if (enabled && ap.hoverId == id) {
        // 暗色下 hover 只能整体调暗；0.85 与主色/成功/危险/信息的预计算 hover 一致。
        fill = D2D1::ColorF(fill.r * 0.85f, fill.g * 0.85f, fill.b * 0.85f);
    }
    box(ap.rt.Get(), ap.brush.Get(), r, fill, 6);
    // 文字只在这里画一次。长标签可传 fSmall 换字体，不再在调用方重复 drawText。
    drawText(ap.rt.Get(), fmt ? fmt : ap.fBody.Get(), ap.brush.Get(), label, r,
             enabled ? (accentBg(bg) ? C_ONACC : C_TEXT) : C_TEXT2,
             DWRITE_TEXT_ALIGNMENT_CENTER);
}

// 卡片/按钮的选中边框：只画边框，不重画文字，避免叠字。
static void selectionOutline(App& a, const D2D_RECT_F& r, bool selected, D2D1_COLOR_F c) {
    outline(a.rt.Get(), a.brush.Get(),
            RR(r.left - 2, r.top - 2, r.right - r.left + 4, r.bottom - r.top + 4),
            selected ? c : C_BORDER, selected ? 2.0f : 1.0f);
}

static void inputBox(App& a, const D2D_RECT_F& r, int id, const std::wstring& label,
                     bool invalid = false) {
    reg(a, r, id + 1000, Kind::Input);
    a.regions.back().selected = (a.focus == id);
    if (a.focus == id) {
        outline(a.rt.Get(), a.brush.Get(), RR(r.left - 2, r.top - 2,
                r.right - r.left + 4, r.bottom - r.top + 4), C_PRIMARY, 2);
    } else if (invalid) {
        outline(a.rt.Get(), a.brush.Get(), RR(r.left - 2, r.top - 2,
                r.right - r.left + 4, r.bottom - r.top + 4), C_DANGER, 2);
    }
    box(a.rt.Get(), a.brush.Get(), r, C_INPUT, 4);
    outline(a.rt.Get(), a.brush.Get(), r, invalid ? C_DANGER : C_BORDER);
    if (a.focus != id) {
        std::wstring v = a.text.count(id) ? a.text[id] : L"";
        drawText(a.rt.Get(), a.fSmall.Get(), a.brush.Get(), v,
                 RR(r.left + 8, r.top, r.right - r.left - 12, r.bottom - r.top),
                 invalid ? C_DANGER_TEXT : C_TEXT);
    }
    (void)label;
}

static void positionEdit(App& a, const D2D_RECT_F& field) {
    const int height = std::max(1, static_cast<int>(std::ceil(21 * a.fontScale)));
    ::SetWindowPos(a.edit, nullptr, static_cast<int>(field.left + 7 * a.sx),
        static_cast<int>((field.top + field.bottom - height) / 2),
        static_cast<int>(field.right - field.left - 14 * a.sx), height,
        SWP_NOACTIVATE | SWP_NOZORDER);
}

static void beginEdit(App& a, const Region& field) {
    if (!a.edit) {
        if (!a.editBrush) a.editBrush = ::CreateSolidBrush(RGB(0x12, 0x1A, 0x24));
        if (!a.editBrush) {
            AppError err{L"无法打开配置输入框", L"系统未能创建暗色输入框背景。",
                         L"关闭不用的窗口后重试，或重启 LanStream。", L"", L"EDIT_BRUSH"};
            showError(a, err);
            return;
        }
        a.edit = ::CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL,
            0, 0, 0, 0, a.hwnd, nullptr, ::GetModuleHandleW(nullptr), nullptr);
        if (!a.edit) {
            showError(a, makeWin32Error(L"打开配置输入框", ::GetLastError(), L"重启 LanStream 后重试。"));
            return;
        }
        ::SendMessageW(a.edit, WM_SETFONT, reinterpret_cast<WPARAM>(a.editFont), FALSE);
        ::SendMessageW(a.edit, EM_SETLIMITTEXT, 1024, 0);
        ::SendMessageW(a.edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
    }
    a.focus = field.id - 1000;
    ::SetWindowTextW(a.edit, a.text[a.focus].c_str());
    positionEdit(a, field.r);
    a.editLayoutDirty = false;
    ::ShowWindow(a.edit, SW_SHOW);
    ::SetFocus(a.edit);
    ::SendMessageW(a.edit, EM_SETSEL, 0, -1);
}

static void card(App& a, const D2D_RECT_F& r, const std::wstring& title) {
    box(a.rt.Get(), a.brush.Get(), RR(r.left, r.top + 2, r.right - r.left, r.bottom - r.top), C_SHADOW, 8);
    box(a.rt.Get(), a.brush.Get(), r, C_SURFACE, 8);
    outline(a.rt.Get(), a.brush.Get(), r, C_BORDER);
    if (!title.empty()) {
        lineText(a, a.fHead.Get(), title, (r.left + 18) / a.sx, (r.top + 10) / a.sy, C_TEXT);
    }
}

// ---------- 字段校验 ----------
static bool fieldValid(const FieldDef& f, const std::wstring& v) {
    if (v.empty()) return f.id == F_ADAPTER || f.id == F_TARGET_IP || f.id == F_TARGET_MAC ||
                          f.id == F_FWD_IP || f.id == F_FWD_PORT;
    if (f.min == 0 && f.max == 0) {
        if (f.id == F_ROLE) return v == L"sender" || v == L"receiver";
        if (f.id == F_PROTOCOL) return v == L"ether" || v == L"udp" || v == L"auto" || v == L"ndi";
        if (f.id == F_UDP_RAW) return v == L"0" || v == L"1";
        if (f.id == F_FWD_IP || f.id == F_TARGET_IP) return isValidIpv4(wideToUtf8(v));
        if (f.id == F_TARGET_MAC) return isValidMac(wideToUtf8(v));
        return true;
    }
    int n = 0;
    return parseInt(wideToUtf8(v), f.min, f.max, n);
}

static void syncTextFromConfig(App& a) {
    a.shotSender = a.ini.get("Screenshot", "sender", "0") == "1";
    a.shotReceiver = a.ini.get("Screenshot", "receiver", "0") == "1";
    a.shotInput = a.ini.get("Screenshot", "input_only", "0") == "1";
    const auto shotDirectory = a.ini.get("Screenshot", "directory", "");
    try {
        a.text[F_SHOT_DIR] = screenshot::directoryPath(guiConfigPath(), shotDirectory).wstring();
    } catch (const std::filesystem::filesystem_error&) {
        a.text[F_SHOT_DIR] = utf8ToWide(shotDirectory);
    }
    a.text[F_SHOT_INTERVAL] = std::to_wstring(screenshot::readIntervalMs(a.ini));
    a.phoneMode = phoneModeFromConfig(a.cfg);
    a.ndiReceivePanel = !a.cfg.isSender() && a.cfg.receiverProtocol == "ndi";
    a.ndiSource = a.ini.get("Receiver", "ndi_source");
    a.ndiObs = a.ini.get("Receiver", "udp_forward_format") != "lstr";
    auto put = [&](int id, const std::string& v) { a.text[id] = utf8ToWide(v); };
    put(F_ROLE, a.cfg.role);
    put(F_PROTOCOL, a.cfg.activeProtocol());
    put(F_ADAPTER, a.cfg.adapterGuid);
    put(F_TARGET_IP, a.cfg.targetIp);
    put(F_TARGET_MAC, a.cfg.targetMac);
    put(F_SENDER_PORT, std::to_string(a.cfg.port));
    put(F_CROP, std::to_string(a.cfg.crop));
    put(F_FPS, std::to_string(a.cfg.fps));
    put(F_QUALITY, std::to_string(a.cfg.quality));
    put(F_PAYLOAD, std::to_string(a.cfg.maxPayload));
    put(F_UDP_RAW, std::to_string(a.cfg.udpRaw));
    put(F_LISTEN_PORT, std::to_string(a.cfg.listenPort));
    put(F_FWD_IP, a.cfg.forwardIp);
    put(F_FWD_PORT, std::to_string(a.cfg.forwardPort));
    a.text[F_AUTO_HOST] = utf8ToWide(a.ini.get("Automation", "phone_host", ""));
    a.text[F_AUTO_PORT] = utf8ToWide(a.ini.get("Automation", "phone_port", "8765"));
    a.text[F_AUTO_TOKEN] = utf8ToWide(a.ini.get("Automation", "phone_token", ""));
    a.text[F_AUTO_SRV_PORT] = utf8ToWide(a.ini.get("Automation", "mcp_port", "8791"));
    a.text[F_AUTO_SRV_TOKEN] = utf8ToWide(a.ini.get("Automation", "mcp_token", ""));
    a.text[F_AUTO_IMAGE] = utf8ToWide(a.ini.get("Automation", "target_image", ""));
}

static bool collectSettings(App& a, ConfigData& out, AppError& err) {
    for (const FieldDef& f : g_fields) {
        std::wstring v = a.text.count(f.id) ? a.text[f.id] : L"";
        if (!fieldValid(f, v)) {
            err.what = L"配置值不合法";
            err.why = L"字段「" + std::wstring(f.label) + L"」当前值「" + v +
                      L"」不在允许范围内。";
            switch (f.id) {
            case F_ROLE: err.next = L"发送端填 sender，接收端填 receiver。"; break;
            case F_PROTOCOL: err.next = L"普通网络填 udp，网线直连可填 ether，接收双路填 auto。"; break;
            case F_TARGET_MAC: err.next = L"填接收电脑的 MAC，例如 00:11:22:33:44:55。"; break;
            case F_TARGET_IP:
            case F_FWD_IP: err.next = L"填接收设备的 IPv4，例如 192.168.1.20。"; break;
            default: err.next = L"请填写界面标出的范围 " + std::wstring(f.unit) + L"。"; break;
            }
            err.detail = L"字段=" + std::wstring(f.label) + L" 当前值=" + v +
                         L" 范围=" + (f.unit ? std::wstring(f.unit) : L"见界面提示");
            err.code = L"CONFIG_INVALID_" + std::to_wstring(f.id);
            return false;
        }
    }
    const auto& role = a.text[F_ROLE];
    const auto& protocol = a.text[F_PROTOCOL];
    if (role == L"sender" && (protocol == L"auto" || protocol == L"ndi")) {
        err = {L"发射端需要指定连接方式", L"双路自动接收仅适用于接收端。",
               L"普通网络选 udp，网线直连可选 ether。", L"协议=auto", L"CFG_SENDER_PROTOCOL"};
        return false;
    }
    if (role == L"sender" && a.text[F_TARGET_IP].empty() &&
        (protocol == L"udp" || a.text[F_TARGET_MAC].empty())) {
        err = {L"缺少接收设备的地址", L"请指定接收画面的手机或电脑。",
               protocol == L"udp" ? L"填写手机接收页的本机 IPv4 或接收电脑的 IPv4。" : L"填写接收电脑的 MAC，或填写同网段的 IPv4。",
               L"", L"CFG_TARGET_REQUIRED"};
        return false;
    }
    // 转发关闭时端口为 0 是合法值；填了转发 IP 就必须填 1-65535 端口。
    {
        std::wstring fip = a.text.count(F_FWD_IP) ? a.text[F_FWD_IP] : L"";
        std::wstring fport = a.text.count(F_FWD_PORT) ? a.text[F_FWD_PORT] : L"";
        if (!fip.empty() && _wtoi(fport.c_str()) <= 0) {
            err.what = L"UDP 转发端口未设置";
            err.why = L"已填写转发 IP，但转发端口为 0 或空。";
            err.next = L"填写 1-65535 的端口；不需要转发时清空转发 IP。";
            err.detail = L"转发 IP=" + fip + L" 转发端口=" + fport;
            err.code = L"CFG_FWD_PORT_REQUIRED";
            return false;
        }
    }
    out = a.cfg;
    out.role = wideToUtf8(a.text[F_ROLE]);
    if (out.isSender()) out.senderProtocol = wideToUtf8(protocol);
    else out.receiverProtocol = wideToUtf8(protocol);
    if (out.isSender() && protocol != L"udp") {
        out.udpDxjp = false;
        out.udpRawChunked = false;
    }
    out.adapterGuid = wideToUtf8(a.text[F_ADAPTER]);
    out.targetIp = wideToUtf8(a.text[F_TARGET_IP]);
    out.targetMac = wideToUtf8(a.text[F_TARGET_MAC]);
    out.port = _wtoi(a.text[F_SENDER_PORT].c_str());
    out.crop = _wtoi(a.text[F_CROP].c_str());
    out.fps = _wtoi(a.text[F_FPS].c_str());
    out.quality = ether_stream::jpegQuality(_wtoi(a.text[F_QUALITY].c_str()));
    out.maxPayload = _wtoi(a.text[F_PAYLOAD].c_str());
    out.udpRaw = _wtoi(a.text[F_UDP_RAW].c_str());
    out.listenPort = _wtoi(a.text[F_LISTEN_PORT].c_str());
    out.forwardIp = wideToUtf8(a.text[F_FWD_IP]);
    out.forwardPort = out.forwardIp.empty() ? 0 : _wtoi(a.text[F_FWD_PORT].c_str());
    return true;
}

// ---------- 页面绘制 ----------
static void drawTopBar(App& a) {
    ID2D1RenderTarget* rt = a.rt.Get();
    D2D1_RECT_F top = scaled(a, 0, 0, 1280, 48);
    box(rt, a.brush.Get(), top, C_SURFACE, 0);
    lineText(a, a.fTitle.Get(), L"LanStream", 20, 6, C_TEXT);
    lineText(a, a.fSmall.Get(), L"局域网高帧率视频传输", 160, 12, C_TEXT2);
    // 向导期间角色尚未落定（或未确定），用中性的“配置中”代替角色徽标，
    // 避免与向导当前选中的角色冲突。保存后 wizardActive=false，恢复真实角色。
    bool pending = a.wizardActive;
    std::wstring badge = pending ? L"配置中" : (a.cfg.isSender() ? L"发送端" : L"接收端");
    D2D1_COLOR_F badgeBg = pending ? C_SURFACE2 : (a.cfg.isSender() ? C_INFO : C_SUCCESS);
    D2D1_COLOR_F badgeFg = pending ? C_TEXT : C_ONACC;
    D2D_RECT_F br = scaled(a, 986, 10, 84, 28);
    box(rt, a.brush.Get(), br, badgeBg, 6);
    drawText(rt, a.fSmall.Get(), a.brush.Get(), badge, br, badgeFg, DWRITE_TEXT_ALIGNMENT_CENTER);
    const bool warm = (a.tickCount / 27) % 2 == 0;
    const auto tutorial = scaled(a, 1082, 3, 178, 42);
    button(a, tutorial, L"⚠  使用教程", CMD_TUTORIAL,
           D2D1::ColorF(warm ? 0x804300 : 0x852F3D), true, false, a.fHead.Get());
    outline(rt, a.brush.Get(), tutorial, D2D1::ColorF(warm ? 0xFFD16A : 0xFFA1A6), 2);
}

static void drawTabs(App& a) {
    ID2D1RenderTarget* rt = a.rt.Get();
    box(rt, a.brush.Get(), scaled(a, 0, 48, 1280, 44), C_SURFACE, 0);
    struct T { const wchar_t* name; int id; };
    T tabs[] = {{L"运行", CMD_TAB_RUN}, {L"诊断", CMD_TAB_DIAG}, {L"HzBox", CMD_HZBOX}, {L"截图", CMD_SHOT_TAB}, {L"设置", CMD_TAB_SET}, {L"自动化", CMD_TAB_AUTO}};
    for (int i = 0; i < static_cast<int>(ARRAYSIZE(tabs)); ++i) {
        D2D_RECT_F r = scaled(a, 20 + i * 110, 52, 100, 36);
        bool sel = (i == 0 && a.tab == 0) || (i == 1 && a.tab == 1) ||
                   (i == 2 && a.hzboxProcess && !a.hzboxClosePending) || (i == 3 && a.tab == 3) ||
                   (i == 4 && a.tab == 2) || (i == 5 && a.tab == 4);
        button(a, r, tabs[i].name, tabs[i].id, sel ? C_PRIMARY : C_SURFACE2, true, sel);
    }
}

// 日志完整性：不按字符数截断，不追加省略号。
// 绘制时按单行高度 + 全宽矩形 + CLIP，超长行不换行、不叠行；
// 超出可视宽度的部分通过横向滚动查看，右侧绘制“→”提示仍有内容。
static float logTextWidth(App& a, const std::wstring& s) {
    if (!a.dwrite || !a.fMono) return static_cast<float>(s.size()) * 7.0f * a.sx;
    ComPtr<IDWriteTextLayout> layout;
    HRESULT hr = a.dwrite->CreateTextLayout(s.c_str(), static_cast<UINT32>(s.size()),
        a.fMono.Get(), 100000.0f, 100.0f, layout.ReleaseAndGetAddressOf());
    if (FAILED(hr) || !layout) return static_cast<float>(s.size()) * 7.0f * a.sx;
    DWRITE_TEXT_METRICS m{};
    if (FAILED(layout->GetMetrics(&m))) return static_cast<float>(s.size()) * 7.0f * a.sx;
    return m.width;
}

static void drawLogLine(App& a, const std::wstring& s, float x, float y, float w,
                        D2D1_COLOR_F c) {
    if (!a.rt || !a.fMono) return;
    drawText(a.rt.Get(), a.fMono.Get(), a.brush.Get(), s,
             RR(x - static_cast<float>(a.logScroll) * a.sx, y, w, 18 * a.sy), c,
             DWRITE_TEXT_ALIGNMENT_LEADING, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

static ConfigData selectedConfig(const App& a) {
    ConfigData cfg = a.cfg;
    if (cfg.isSender()) {
        cfg.ndi = a.phoneMode == PhoneMode::Ndi;
        cfg.udpDxjp = a.phoneMode == PhoneMode::Dxjp;
        cfg.udpRawChunked = a.phoneMode == PhoneMode::Obs;
        if (cfg.udpDxjp || cfg.udpRawChunked) {
            cfg.senderProtocol = "udp";
            cfg.targetIp = wideToUtf8(a.text.at(F_TARGET_IP));
            cfg.port = _wtoi(a.text.at(F_SENDER_PORT).c_str());
        } else if (a.phoneMode == PhoneMode::Standard && phoneModeFromConfig(a.cfg) != PhoneMode::Standard) {
            cfg.senderProtocol = a.ini.get("Sender", "standard_protocol", cfg.senderProtocol);
            cfg.targetIp = a.ini.get("Sender", "standard_target_ip", cfg.targetIp);
            cfg.port = std::atoi(a.ini.get("Sender", "standard_port", std::to_string(cfg.port)).c_str());
            cfg.quality = ether_stream::jpegQuality(
                std::atoi(a.ini.get("Sender", "standard_quality", std::to_string(cfg.quality)).c_str()));
            cfg.udpRaw = std::atoi(a.ini.get("Sender", "standard_udp_raw", "0").c_str());
        }
    } else if (a.ndiReceivePanel) {
        cfg.receiverProtocol = "ndi";
    } else if (cfg.receiverProtocol == "ndi") {
        cfg.receiverProtocol = a.ini.get("Receiver", "previous_protocol", "udp");
    }
    return cfg;
}

static std::wstring selectedModeLabel(const App& a, const ConfigData& cfg) {
    if (cfg.isSender() && a.phoneMode != PhoneMode::Standard) return phoneModeLabel(a.phoneMode);
    if (cfg.activeProtocol() == "ndi") return L"NDI";
    if (cfg.activeProtocol() == "auto") return L"UDP + ETHER";
    return cfg.activeProtocol() == "udp" ? L"UDP" : L"ETHER";
}

static void refreshSelectedDiagnostics(App& a) {
    const auto cfg = selectedConfig(a);
    refreshDiagnostics(a.diags, cfg, a.ini);
    if (a.engine.running() && !cfg.isSender()) {
        for (auto& d : a.diags) {
            if (d.name != L"端口占用" || d.status == 3) continue;
            d.status = 1;
            d.why = L"接收引擎正在运行，端口可能由本程序监听。";
            d.next = L"如需单独确认端口是否可绑定，请停止接收后重新检查。";
        }
    }
}

static void drawStatusBar(App& a) {
    ID2D1RenderTarget* rt = a.rt.Get();
    D2D_RECT_F bar = scaled(a, 0, 736, 1280, 64);
    box(rt, a.brush.Get(), bar, C_SURFACE, 0);
    outline(rt, a.brush.Get(), bar, C_BORDER, 1);
    // 状态栏两行：临时反馈 / 配置摘要。960×640 下避免单行溢出。
    // 不提供键盘快捷键，保存/复制成功后仅显示 2.5 秒临时反馈。
    if (!a.notice.empty() && ::GetTickCount64() < a.noticeUntil) {
        lineText(a, a.fSmall.Get(), a.notice, 20, 742, C_SUCCESS_TEXT);
    } else {
        a.notice.clear();
    }
    // 完整路径保留在“设置”页、错误提示与日志中，状态栏只显示文件名。
    std::wstring full = guiConfigPath();
    size_t slash = full.find_last_of(L"\\/");
    std::wstring file = (slash == std::wstring::npos) ? full : full.substr(slash + 1);
    const auto cfg = selectedConfig(a);
    std::wstring info = L"配置：" + file + L"  ·  " +
        (cfg.isSender() ? L"发送" : L"接收") + L" · " + selectedModeLabel(a, cfg);
    if (a.screenshotOnly && a.engine.running()) info = L"配置：" + file + L"  ·  独立全屏截图";
    else if (!(cfg.isSender() && cfg.ndi) && cfg.activeProtocol() != "ndi" && cfg.activeProtocol() != "ether")
        info += L" · 端口=" + std::to_wstring(cfg.isSender() ? cfg.port : cfg.listenPort);
    if (a.engine.pid()) info += L"  ·  PID=" + std::to_wstring(a.engine.pid());
    if (a.exitCodeKnown) info += L"  ·  退出码=" + std::to_wstring(a.lastExitCode);
    drawText(rt, a.fSmall.Get(), a.brush.Get(), info, scaled(a, 20, 760, 930, 30), C_TEXT2,
             DWRITE_TEXT_ALIGNMENT_LEADING, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    D2D_RECT_F link = scaled(a, 970, 760, 290, 30);
    reg(a, link, CMD_AUTHOR, Kind::Button);
    drawText(rt, a.fSmall.Get(), a.brush.Get(), L"https://github.com/yezijinn", link,
             C_PRIMARY_TEXT, DWRITE_TEXT_ALIGNMENT_TRAILING, D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

// Explicit INI capture targets keep their own scope and settings.
static bool customCapture(const IniStore& ini) {
    return ini.get("Sender","capture_mode","0")!="0" ||
           !ini.get("Sender","capture_window").empty() || !ini.get("Sender","capture_pid").empty();
}

static void drawRunPage(App& a) {
    ID2D1RenderTarget* rt = a.rt.Get();
    const auto cfg = selectedConfig(a);
    // 顶部状态条
    D2D_RECT_F hdr = scaled(a, 20, 104, 1240, 68);
    card(a, hdr, L"");
    std::wstring proto = selectedModeLabel(a, cfg);
    if (a.phoneMode != PhoneMode::Standard) proto = phoneModeLabel(a.phoneMode);
    if (a.ndiReceivePanel) proto = L"NDI";
    std::wstring role = a.cfg.isSender() ? L"发送端" : L"接收端";
    std::wstring peer = a.cfg.isSender()
        ? (cfg.activeProtocol() == "udp" ? L"目标 " + utf8ToWide(cfg.targetIp)
                                         : L"目标 MAC " + utf8ToWide(cfg.targetMac))
        : L"监听 " + std::to_wstring(a.cfg.listenPort);
    if (a.phoneMode == PhoneMode::Ndi) peer = L"NDI 源名称：LanStream";
    if (a.ndiReceivePanel) peer = utf8ToWide(a.ndiSource);
    lineText(a, a.fHead.Get(), role + L" · " + proto, 38, 118, C_TEXT);
    lineText(a, a.fBody.Get(), peer, 38, 144, C_TEXT2);
    bool run = a.engine.running();
    D2D1_COLOR_F dot = run ? C_SUCCESS_TEXT : C_TEXT2;
    box(rt, a.brush.Get(), scaled(a, 1216, 124, 16, 16), dot, 8);
    std::wstring engineState = run ? L"运行中" : L"已停止";
    if (run && a.engine.pid()) engineState += L" · PID " + std::to_wstring(a.engine.pid());
    lineText(a, a.fSmall.Get(), engineState, 1030, 126, C_TEXT2);

    // 运行页布局（1280×800 逻辑坐标；底部日志全宽，状态栏 736..800 不遮挡）：
    //   左列 连接信息 20,184,616,124 / 运行统计 20,316,616,124 / 开始-停止 20,448,616,40
    //   右列 接收端预览 644,184,616,280（主预览位，高度足以看清 640×640 画面）
    //   底部 引擎日志 20,496,1240,232（全宽，状态栏之上）
    D2D_RECT_F conn = scaled(a, 20, 184, 616, 130);
    card(a, conn, L"连接信息");
    std::wstring mode = selectedModeLabel(a, cfg);
    auto line = [&](int y, const std::wstring& k, const std::wstring& v) {
        lineText(a, a.fSmall.Get(), k, 38, static_cast<float>(y), C_TEXT2);
        lineText(a, a.fBody.Get(), v, 170, static_cast<float>(y), C_TEXT);
    };
    if (a.ndiReceivePanel) {
        line(216, L"连接方式", L"NDI 接收");
        line(240, L"转发格式", a.ndiObs ? L"OBS UDP" : L"常规 UDP");
        line(264, L"转发地址", a.text[F_FWD_IP] + L":" + a.text[F_FWD_PORT]);
    } else if (a.phoneMode == PhoneMode::Ndi) {
        line(216, L"连接方式", L"NDI High Bandwidth");
        line(240, L"NDI 源名称", L"LanStream");
        line(264, L"接收方式", L"在接收软件中选择 LanStream 源");
    } else if (a.phoneMode != PhoneMode::Standard) {
        mode = phoneModeLabel(a.phoneMode);
        line(216, L"连接方式", mode);
        line(240, L"目标", a.text[F_TARGET_IP] + L":" + a.text[F_SENDER_PORT]);
        if (a.phoneMode == PhoneMode::Dxjp) {
            if (customCapture(a.ini)) {
                lineText(a,a.fSmall.Get(),L"采集范围由高级配置指定",396,194,C_TEXT2);
            } else {
                const bool wgc = a.ini.get("Sender","dxjp_screen_wgc","0")=="1";
                const bool fine = !wgc && a.ini.get("Sender","dxgi_fine_timer","0")=="1";
                const bool canChange = !run && !(a.jobs && a.jobs->active());
                lineText(a,a.fSmall.Get(),L"桌面采集",185,194,C_TEXT2);
                auto option = [&](int left, const wchar_t* text, int command, bool selected) {
                    const auto rect=scaled(a,left,191,116,24);
                    button(a,rect,text,command,selected?C_PRIMARY:C_SURFACE2,canChange,selected,a.fSmall.Get());
                    selectionOutline(a,rect,selected,C_PRIMARY_TEXT);
                };
                option(256,L"DXGI 常规",CMD_DXJP_DESKTOP,!wgc && !fine);
                option(378,L"DXGI 高刷",CMD_DXJP_FINE,fine);
                option(500,L"WGC 少漏图",CMD_DXJP_WGC,wgc);
            }
            const bool detail = a.ini.get("Sender","jpeg_detail","0")=="1";
            const bool large = a.ini.get("Sender","dxjp_payload","1200")=="1400";
            button(a,scaled(a,38,260,138,24),large ? L"标准分片 1400" : L"兼容分片 1200",
                   CMD_DXJP_SIZE,C_SURFACE2,!run && !(a.jobs && a.jobs->active()));
            lineText(a,a.fSmall.Get(),large ? L"旧版收不到画面？停发后点左侧切回 1200。" :
                     L"旧版优先用 1200。停发后点左侧可试 1400。",186,262,C_TEXT2);
            button(a,scaled(a,38,286,138,24),detail ? L"色彩细节：增强" : L"色彩细节：标准",
                   CMD_JPEG_DETAIL,detail ? C_PRIMARY : C_SURFACE2,!run && !(a.jobs && a.jobs->active()));
            const bool restart=a.ini.get("Sender","jpeg_restart","0")=="1";
            button(a,scaled(a,186,286,152,24),restart ? L"并行解码：开" : L"并行解码：关",
                   CMD_JPEG_RESTART,restart ? C_PRIMARY : C_SURFACE2,!run && !(a.jobs && a.jobs->active()));
            lineText(a,a.fSmall.Get(),L"新版手机端可试，旧版保持关闭。",348,287,C_TEXT2);
        } else line(264,L"自动分包",L"每包 1024 字节，末包补零");
    } else {
        line(216, L"连接方式", mode);
        line(240, L"网卡", utf8ToWide(a.cfg.adapterGuid.empty() ? std::string("自动选择") : a.cfg.adapterGuid));
        line(264, a.cfg.isSender() ? L"目标" : L"监听",
         a.cfg.isSender() ? (cfg.activeProtocol() == "udp" ? utf8ToWide(cfg.targetIp) : utf8ToWide(cfg.targetMac))
                          : std::to_wstring(a.cfg.listenPort));
        line(288, L"分片", std::to_wstring(a.cfg.maxPayload) + L" 字节");
    }

    D2D_RECT_F stats = scaled(a, 20, 322, 616, 118);
    card(a, stats, L"运行统计");
    double fps = run ? a.engine.fps() : -1;
    std::wstring fpsText = fps >= 0 ? std::to_wstring(static_cast<int>(fps)) : L"—";
    lineText(a, a.fSmall.Get(), L"FPS", 38, 354, C_TEXT2);
    lineText(a, a.fBody.Get(), fpsText, 80, 354, C_DANGER_TEXT);
    lineText(a, a.fSmall.Get(), L"状态", 220, 354, C_TEXT2);
    lineText(a, a.fBody.Get(), run ? L"运行中" : L"已停止", 264, 354, C_TEXT);
    lineText(a, a.fSmall.Get(), L"运行时长", 400, 354, C_TEXT2);
    unsigned long long sec = a.engine.runSeconds();
    wchar_t tt[64]{};
    swprintf_s(tt, L"%llu:%02llu:%02llu", sec / 3600, (sec / 60) % 60, sec % 60);
    lineText(a, a.fBody.Get(), tt, 480, 354, C_TEXT);
    lineText(a, a.fSmall.Get(), a.ndiReceivePanel
                 ? L"原神的 OBS 网络输入请选择 OBS UDP 转发。"
                 : a.phoneMode == PhoneMode::Standard
                 ? L"普通网络预设 800 字节，支持巨型帧的 2.5G 链路可用 8000。"
                 : a.phoneMode == PhoneMode::Ndi
                     ? L"电脑先点「开始」，手机再搜索 NDI 来源，选择 LanStream。"
                     : a.phoneMode == PhoneMode::Dxjp ? L"手机先选专用 UDP 并开始接收。尺寸填模型边长。" : L"只适用于 OBS UDP 接收端。tflite 手机请选择专用 UDP。",
             38, 382, C_PRIMARY_TEXT);
    if (a.engine.lowFps() && a.ndiReceivePanel) {
        lineText(a, a.fSmall.Get(), L"接收帧率偏低。请检查发送端帧率和网络连接。", 38, 410, C_WARNING);
    } else if (run && !a.ndiReceivePanel &&
               a.engine.captureCounters().rate.state == ether_stream::CaptureRate::InputLimited) {
        const auto& rate = a.engine.captureCounters().rate;
        const auto text = L"每秒约取到 " + std::to_wstring((rate.inputTenths + 5) / 10) +
            L" 张图。若画面持续在动，" + (rate.tryFps
                ? L"可试 " + std::to_wstring(rate.tryFps) + L" FPS。"
                : std::wstring(L"请试低一档帧率。"));
        lineText(a, a.fSmall.Get(), text, 38, 410, C_WARNING);
    } else if (run && !a.ndiReceivePanel &&
               a.engine.captureCounters().rate.state == ether_stream::CaptureRate::OutputLimited) {
        lineText(a, a.fSmall.Get(), L"取图接近目标，发送偏慢。请检查限帧、编码和发送耗时。", 38, 410, C_WARNING);
    } else if (!a.ndiReceivePanel && a.cfg.isSender() && a.phoneMode==PhoneMode::Dxjp &&
               !customCapture(a.ini) && a.ini.get("Sender","dxjp_screen_wgc","0")=="1") {
        lineText(a,a.fSmall.Get(),L"WGC 可能增加延迟和显卡负担。游戏掉帧时，停发后切回 DXGI。",38,410,C_WARNING);
    } else if (!a.ndiReceivePanel && a.cfg.isSender() && a.phoneMode==PhoneMode::Dxjp &&
               !customCapture(a.ini) && a.ini.get("Sender","dxgi_fine_timer","0")=="1") {
        lineText(a,a.fSmall.Get(),L"屏幕和目标均达 165 Hz 时请求更精细的计时，可能增加系统唤醒。",38,410,C_TEXT2);
    } else if (a.engine.lowFps()) {
        lineText(a, a.fSmall.Get(),
                 L"帧率偏低。请检查画面是否在动，或试用窗口采集。",
                 38, 410, C_WARNING);
    } else if (!a.ndiReceivePanel && a.phoneMode == PhoneMode::Standard) {
        lineText(a, a.fSmall.Get(), L"需要按 MAC 发帧时选 ETHER 网线直连，需 Npcap 和管理员权限。",
                 38, 410, C_TEXT2);
    }

    D2D_RECT_F startBtn = scaled(a, 20, 448, 616, 40);
    button(a, startBtn, run ? L"停止" : L"开始", CMD_START, run ? C_DANGER : C_PRIMARY);

    // 右列主预览位：与连接信息同高起步，高 280 逻辑像素，足以看清 640×640 画面。
    // 发送端显示“预览在接收端”空状态；接收端实时绘制共享内存画面。
    D2D_RECT_F pv = scaled(a, 644, 184, 616, 280);
    card(a, pv, a.cfg.isSender() ? L"发射模式" :
                  a.ndiReceivePanel && !run ? L"NDI 接收与转发" : L"接收端预览");
    if (!a.cfg.isSender()) {
        if (!run && a.ndiReceivePanel) {
            button(a, scaled(a, 662, 224, 128, 30), L"常规接收", CMD_NDI_PREVIEW, C_SURFACE2);
            button(a, scaled(a, 798, 224, 128, 30),
                   a.ndiSearch.valid() ? L"搜索中…" : L"搜索 NDI 源", CMD_NDI_SEARCH, C_PRIMARY, !a.ndiSearch.valid());
            button(a, scaled(a, 934, 224, 148, 30), L"OBS UDP 转发", CMD_NDI_OBS, a.ndiObs ? C_PRIMARY : C_SURFACE2);
            button(a, scaled(a, 1090, 224, 150, 30), L"常规 UDP 转发", CMD_NDI_LSTR, !a.ndiObs ? C_PRIMARY : C_SURFACE2);
            const auto source = a.ndiSource.empty() ? a.ndiSearchStatus : utf8ToWide(a.ndiSource);
            drawText(rt, a.fSmall.Get(), a.brush.Get(), source,
                     scaled(a, 734, 260, 386, 30), C_TEXT, DWRITE_TEXT_ALIGNMENT_LEADING, D2D1_DRAW_TEXT_OPTIONS_CLIP);
            button(a, scaled(a, 662, 260, 65, 30), L"上一个", CMD_NDI_PREV, C_SURFACE2, a.ndiSources.size() > 1);
            button(a, scaled(a, 1128, 260, 112, 30), L"下一个源", CMD_NDI_NEXT, C_SURFACE2, a.ndiSources.size() > 1);
            lineText(a, a.fSmall.Get(), L"转发 IP", 662, 300, C_TEXT);
            lineText(a, a.fSmall.Get(), L"转发端口", 662, 338, C_TEXT);
            lineText(a, a.fSmall.Get(), L"裁剪宽度", 662, 376, C_TEXT);
            lineText(a, a.fSmall.Get(), L"JPEG 画质", 662, 414, C_TEXT);
            inputBox(a, scaled(a, 822, 296, 418, 30), F_FWD_IP, L"转发 IP");
            inputBox(a, scaled(a, 822, 334, 418, 30), F_FWD_PORT, L"转发端口");
            inputBox(a, scaled(a, 822, 372, 418, 30), F_CROP, L"裁剪宽度");
            inputBox(a, scaled(a, 822, 410, 418, 30), F_QUALITY, L"JPEG 画质");
        } else {
        if (!run) button(a, scaled(a, 1060, 194, 180, 32), L"NDI 接收", CMD_NDI_RECEIVE, C_PRIMARY);
        a.preview.tick(rt, a.factory.Get());
        if (a.preview.bitmap() && a.preview.width() > 0) {
            float bw = static_cast<float>(a.preview.width());
            float bh = static_cast<float>(a.preview.height());
            float availW = (pv.right - pv.left) - 36 * a.sx;
            float availH = (pv.bottom - pv.top) - 52 * a.sy;
            float sc = std::min(availW / bw, availH / bh);
            D2D_RECT_F dst = D2D1::RectF(pv.left + 18 * a.sx + (availW - bw * sc) / 2,
                                         pv.top + 34 * a.sy + (availH - bh * sc) / 2,
                                         pv.left + 18 * a.sx + (availW - bw * sc) / 2 + bw * sc,
                                         pv.top + 34 * a.sy + (availH - bh * sc) / 2 + bh * sc);
            rt->DrawBitmap(a.preview.bitmap(), dst);
            lineText(a, a.fSmall.Get(), a.preview.status(),
                     pv.left / a.sx + 18, pv.bottom / a.sy - 22, C_TEXT2);
        } else {
            lineText(a, a.fBody.Get(), L"暂无画面", pv.left / a.sx + 34, pv.top / a.sy + 50, C_TEXT2);
            lineText(a, a.fSmall.Get(), a.preview.status(),
                     pv.left / a.sx + 18, pv.bottom / a.sy - 22, C_TEXT2);
        }
        }
    } else {
        button(a, scaled(a, 662, 226, 114, 34), L"常规", CMD_PHONE_STANDARD,
               a.phoneMode == PhoneMode::Standard ? C_PRIMARY : C_SURFACE2, !run);
        button(a, scaled(a, 784, 226, 170, 34), L"专用 UDP（DXJP）", CMD_PHONE_DXJP,
               a.phoneMode == PhoneMode::Dxjp ? C_PRIMARY : C_SURFACE2, !run);
        button(a, scaled(a, 962, 226, 130, 34), L"OBS UDP", CMD_PHONE_OBS,
               a.phoneMode == PhoneMode::Obs ? C_PRIMARY : C_SURFACE2, !run);
        button(a, scaled(a, 1100, 226, 142, 34), L"NDI", CMD_NDI,
               a.phoneMode == PhoneMode::Ndi ? C_PRIMARY : C_SURFACE2, !run);
        if (a.phoneMode != PhoneMode::Standard) {
            const wchar_t* labels[] = {L"接收端 IPv4", L"画面端口", L"正方形边长（像素）", L"JPEG 画质（70–100）", a.phoneMode == PhoneMode::Ndi ? L"帧率（至少 1）" : L"帧率（0 不限）"};
            float y = 270.0f;
            for (int i = 0; i < 5; ++i) {
                if (a.phoneMode == PhoneMode::Ndi && kPhoneFields[i] != F_CROP && kPhoneFields[i] != F_FPS) continue;
                lineText(a, a.fSmall.Get(), labels[i], 662, y + 5, C_TEXT);
                if (run) {
                    lineText(a, a.fSmall.Get(), a.text[kPhoneFields[i]], 830, y + 5, C_TEXT);
                } else {
                    inputBox(a, scaled(a, 822.0f, y, 410.0f, 30.0f), kPhoneFields[i], labels[i]);
                }
                y += 36.0f;
            }
        } else {
            lineText(a, a.fSmall.Get(), L"电脑链路请在设置页配置。发给手机时，在此选 APP 使用的模式。",
                     662, 278, C_TEXT2);
        }
    }

    // 引擎日志：整个内容区底部，横向占满，状态栏之上（高 232，可显示 11 行）。
    // 日志行不按字符数截断、不加省略号；超宽行通过横向滚动查看。
    D2D_RECT_F log = scaled(a, 20, 496, 1240, 232);
    // 标题最后画，避免日志正文背景覆盖标题上沿（960×640 下曾出现上半截被裁）。
    card(a, log, L"");
    // 日志正文使用更深的独立背景，与卡片标题拉开层次（仅着色，不改布局）。
    box(rt, a.brush.Get(), D2D1::RectF(log.left + 8 * a.sx, log.top + 40 * a.sy,
                                      log.right - 8 * a.sx, log.bottom - 4 * a.sy), C_LOG_BG, 4);
    const float lineH = 18.0f * a.sy;
    const float textLeft = log.left + 16 * a.sx;
    const float textRight = log.right - 30 * a.sx;
    const float availW = textRight - textLeft;
    float ty = log.top + 44 * a.sy;
    // 裁剪到日志文本区：横向滚动时文字不会溢出卡片边缘。
    D2D_RECT_F clipRect = D2D1::RectF(textLeft, log.top + 40 * a.sy,
                                      textRight, log.bottom - 16 * a.sy);
    rt->PushAxisAlignedClip(clipRect, D2D1_ANTIALIAS_MODE_ALIASED);
    const auto& lines = a.engine.logLines();
    const int maxLines = 8;
    // 8 行 × 18px = 144px：从卡片顶部 34px 起（y=530），到按钮行上方（y=680）结束。
    // 日志仍完整全宽、横向滚动；按钮放在卡片底部右侧，不遮挡文本。
    int shown = 0;
    float maxWidth = 0;
    bool hasOverflow = false;
    for (size_t i = lines.size(); i > 0 && shown < maxLines; --i, ++shown) {
        const std::wstring& one = lines[i - 1];
        float lw = logTextWidth(a, one);
        maxWidth = std::max(maxWidth, lw);
        if (lw > availW) hasOverflow = true;
        drawLogLine(a, one, textLeft, ty, availW, C_TEXT2);
        ty += lineH;
    }
    if (lines.empty()) {
        lineText(a, a.fSmall.Get(), L"尚无日志。点击“开始”后显示。",
                 log.left / a.sx + 16, log.top / a.sy + 60, C_TEXT2);
    }
    rt->PopAxisAlignedClip();
    lineText(a, a.fHead.Get(),
             L"引擎日志（最新 8 行；拖动滚动条查看完整行；完整日志见日志目录）",
             (log.left + 18) / a.sx, (log.top + 10) / a.sy, C_TEXT);
    // 右侧“→”提示：仍有未显示内容时不静默截断。
    if (hasOverflow && a.logScroll < maxWidth - availW) {
        drawText(rt, a.fSmall.Get(), a.brush.Get(), L"→",
                 RR(log.right - 28 * a.sx, log.top + 28 * a.sy, 20 * a.sx, 20 * a.sy),
                 C_INFO_TEXT, DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    // 横向滚动条：轨道与滑块都在日志卡片底部，不遮挡按钮。
    float barY = log.bottom - 12 * a.sy;
    D2D_RECT_F track = D2D1::RectF(textLeft, barY, textRight, barY + 4 * a.sy);
    box(rt, a.brush.Get(), track, C_BORDER, 2);
    float scrollMax = std::max(0.0f, maxWidth - availW);
    if (scrollMax > 0) {
        float thumbW = std::max(40.0f * a.sx, availW * (availW / maxWidth));
        thumbW = std::min(thumbW, availW);
        float thumbX = textLeft + (availW - thumbW) * (a.logScroll / scrollMax);
        D2D_RECT_F thumb = D2D1::RectF(thumbX, barY - 2 * a.sy, thumbX + thumbW, barY + 6 * a.sy);
        box(rt, a.brush.Get(), thumb, C_INFO, 3);
        reg(a, thumb, CMD_LOG_SCROLL, Kind::Button);
        a.logScrollMax = scrollMax;
        a.logTrackX = textLeft;
        a.logTrackW = availW;
        a.logThumbW = thumbW;
    } else {
        a.logScroll = 0;
        a.logScrollMax = 0;
        a.logTrackX = textLeft;
        a.logTrackW = availW;
        a.logThumbW = availW;
    }
    // 日志按钮：单行置于日志卡片右下角，位于状态栏之上。
    button(a, scaled(a, 760, 680, 90, 32), L"清空", CMD_CLEAR_LOG, C_SURFACE2);
    button(a, scaled(a, 858, 680, 90, 32), L"完整日志", CMD_OPEN_LOGFILE, C_SURFACE2);
    button(a, scaled(a, 956, 680, 90, 32), L"复制", CMD_COPY_LOG, C_SURFACE2);
    button(a, scaled(a, 1054, 680, 90, 32), L"刷新", CMD_REFRESH_LOG, C_SURFACE2);
    button(a, scaled(a, 1152, 680, 90, 32), L"目录", CMD_OPEN_LOGDIR, C_SURFACE2);
}

static const wchar_t* diagStatus(int status) {
    switch (status) {
    case 0: return L"通过";
    case 1: return L"待确认";
    case 2: return L"需修复";
    default: return L"(可忽略)当前发射模式不调用";
    }
}

static D2D1_COLOR_F diagColor(int status) {
    if (status == 0) return C_SUCCESS_TEXT;
    if (status == 1) return C_WARNING_TEXT;
    if (status == 2) return C_DANGER_TEXT;
    return C_TEXT2;
}

static void drawDiagPage(App& a) {
    ID2D1RenderTarget* rt = a.rt.Get();
    D2D_RECT_F list = scaled(a, 20, 104, 540, 644);
    card(a, list, L"检查项");
    lineText(a, a.fSmall.Get(), L"当前模式：" + selectedModeLabel(a, selectedConfig(a)),
             38, 140, C_TEXT2);
    button(a, scaled(a, 414, 129, 128, 30), L"重新检查", CMD_REFRESH_DIAG, C_SURFACE2);
    int y = 173;
    for (size_t i = 0; i < a.diags.size(); ++i) {
        D2D_RECT_F r = scaled(a, 32, y, 516, 38);
        bool sel = a.selectedDiag == static_cast<int>(i);
        if (sel) box(rt, a.brush.Get(), r, C_SELECT, 6);
        int id = CMD_DIAG_ITEM_BASE + static_cast<int>(i);
        reg(a, r, id, Kind::ListItem, true, sel);
        D2D1_COLOR_F c = diagColor(a.diags[i].status);
        box(rt, a.brush.Get(), scaled(a, 42, y + 14, 10, 10), c, 5);
        drawText(rt, a.fBody.Get(), a.brush.Get(), a.diags[i].name,
                 scaled(a, 63, y, 265, 38), C_TEXT);
        drawText(rt, a.fSmall.Get(), a.brush.Get(), diagStatus(a.diags[i].status),
                 scaled(a, 330, y, 206, 38), c, DWRITE_TEXT_ALIGNMENT_TRAILING);
        y += 42;
    }
    D2D_RECT_F detail = scaled(a, 576, 104, 684, 644);
    card(a, detail, L"检查详情");
    if (!a.diags.empty()) {
        size_t i = static_cast<size_t>(std::min(a.selectedDiag, static_cast<int>(a.diags.size()) - 1));
        const DiagResult& d = a.diags[i];
        lineText(a, a.fHead.Get(), d.name, detail.left / a.sx + 20, detail.top / a.sy + 44, C_TEXT);
        lineText(a, a.fSmall.Get(), std::wstring(diagStatus(d.status)) +
                 (d.status == 3 ? L"" : L" · 当前模式相关"),
                 596, 180, diagColor(d.status));
        auto section = [&](const wchar_t* label, const std::wstring& body, int top) {
            lineText(a, a.fSmall.Get(), label, 596, static_cast<float>(top), C_PRIMARY_TEXT);
            drawText(rt, a.fBody.Get(), a.brush.Get(), body, scaled(a, 596, top + 22, 635, 60),
                     C_TEXT, DWRITE_TEXT_ALIGNMENT_LEADING, D2D1_DRAW_TEXT_OPTIONS_CLIP);
        };
        section(L"检查什么", d.purpose, 216);
        section(L"检查结果", d.why, 310);
        section(L"如何处理", d.next, 404);
        if (!d.detail.empty()) section(L"技术详情", d.detail, 561);
        if (d.name == L"Npcap 驱动与服务") {
            button(a, scaled(a, 596, 500, 180, 46), L"点击下载Npcap", CMD_NPCAP_DOWNLOAD, C_PRIMARY);
            button(a, scaled(a, 792, 500, 180, 46), L"备用下载Npcap", CMD_NPCAP_BACKUP, C_SURFACE2);
        }
        if (d.name == L"NDI 6 Runtime") {
            button(a, scaled(a, 596, 500, 180, 46), L"点击下载NDI", CMD_NDI_DOWNLOAD, C_PRIMARY);
            button(a, scaled(a, 792, 500, 180, 46), L"备用下载NDI", CMD_NDI_BACKUP, C_SURFACE2);
        }
        button(a, scaled(a, 596, 680, 200, 40), L"复制检查结果", CMD_COPY_DIAG, C_SURFACE2);
    }
}

static void drawSettingsPage(App& a) {
    ID2D1RenderTarget* rt = a.rt.Get();
    D2D_RECT_F left = scaled(a, 20, 104, 620, 588);
    card(a, left, L"核心配置（点击输入框后直接编辑）");
    int y = 148;
    for (size_t i = 0; i < sizeof(g_fields) / sizeof(g_fields[0]); ++i) {
        const FieldDef& f = g_fields[i];
        // 固定行距：标签与输入框同一行。旧版每行累加 72px，14 行溢出到窗口外，
        // 仅前 8 行可见；现改为 38px 行距，14 行完整落在卡片内（底 < 692）。
        D2D_RECT_F lab = scaled(a, 36, y, 196, 30);
        lineText(a, a.fSmall.Get(), f.label, lab.left / a.sx, lab.top / a.sy, C_TEXT2);
        D2D_RECT_F inp = scaled(a, 240, y, 330, 32);
        std::wstring v = a.text.count(f.id) ? a.text[f.id] : L"";
        inputBox(a, inp, f.id, f.label, !fieldValid(f, v) && !v.empty());
        if (f.unit && f.unit[0]) {
            // 单位限制在左卡片内，避免 960 宽时文字压到右卡片。
            drawText(rt, a.fSmall.Get(), a.brush.Get(), f.unit,
                     scaled(a, 574, y, 62, 30), C_TEXT2, DWRITE_TEXT_ALIGNMENT_CENTER);
        }
        y += 38;
    }
    D2D_RECT_F right = scaled(a, 656, 104, 604, 588);
    card(a, right, L"操作与保存");
    std::wstring summary = a.cfg.summary();
    lineText(a, a.fBody.Get(), L"当前配置摘要（保存前确认）：", 676, 150, C_TEXT);
    float ty = 178;
    std::wstring cur;
    size_t pos = 0;
    while ((pos = summary.find(L'\n')) != std::wstring::npos) {
        lineText(a, a.fSmall.Get(), summary.substr(0, pos), 676, ty, C_TEXT2);
        summary.erase(0, pos + 1); ty += 24;
    }
    lineText(a, a.fSmall.Get(), summary, 676, ty, C_TEXT2);
    button(a, scaled(a, 676, 344, 180, 40), L"保存配置", CMD_SAVE, C_PRIMARY);
    button(a, scaled(a, 872, 344, 180, 40), L"重新运行向导", CMD_WIZARD, C_SURFACE2);
    button(a, scaled(a, 676, 400, 180, 40), L"打开配置目录", CMD_OPEN_CFGDIR, C_SURFACE2);
    button(a, scaled(a, 872, 400, 180, 40), L"打开日志目录", CMD_OPEN_LOGDIR, C_SURFACE2);
    button(a, scaled(a, 676, 456, 180, 40), L"关于", CMD_ABOUT, C_SURFACE2);
    button(a, scaled(a, 872, 456, 180, 40),
           !a.silentUpdate && a.updateState == App::UpdateState::Checking ? L"检查中…" : L"检查更新",
           CMD_CHECK_UPDATE,
           GetTickCount64() < a.updateHighlightUntil
               ? C_PRIMARY : C_SURFACE2, a.silentUpdate || a.updateState != App::UpdateState::Checking);
    lineText(a, a.fSmall.Get(), L"配置文件：" + guiConfigPath(), 676, 520, C_TEXT2);
    lineText(a, a.fSmall.Get(), L"只保存点击“保存配置”后的改动；注释可能丢失，键名保留。",
             676, 548, C_TEXT2);
    lineText(a, a.fSmall.Get(), L"非法值显示红框，并在左侧给出范围提示。",
             676, 576, C_TEXT2);
}

static bool wizardIsSender(const App& a);
static void drawWizard(App& a) {
    ID2D1RenderTarget* rt = a.rt.Get();
    D2D1_RECT_F overlay = scaled(a, 0, 48, 1280, 712);
    box(rt, a.brush.Get(), overlay, D2D1::ColorF(C_CANVAS.r, C_CANVAS.g, C_CANVAS.b, 0.96f), 0);
    D2D_RECT_F dlg = scaled(a, 180, 96, 920, 600);
    card(a, dlg, L"");
    lineText(a, a.fTitle.Get(), L"首次启动向导", 212, 120, C_TEXT);
    std::wstring step = L"第 " + std::to_wstring(a.wizardStep) + L" / 4 步";
    drawText(rt, a.fBody.Get(), a.brush.Get(), step,
             scaled(a, 940, 116, 128, 36),
             C_PRIMARY_TEXT, DWRITE_TEXT_ALIGNMENT_TRAILING);
    for (int i = 1; i <= 4; ++i) {
        D2D_RECT_F dot = scaled(a, 220 + i * 36, 148, 12, 12);
        box(rt, a.brush.Get(), dot, i <= a.wizardStep ? C_PRIMARY : C_BORDER, 6);
    }
    if (a.wizardStep == 1) {
        // 角色卡片上移到 206 起、高 150，让出当前选择提示的空间。
        bool sender = wizardIsSender(a);
        D2D_RECT_F s = scaled(a, 260, 206, 360, 150);
        D2D_RECT_F r = scaled(a, 660, 206, 360, 150);
        lineText(a, a.fHead.Get(), L"1. 这台电脑负责发送还是接收？", 212, 180, C_TEXT);
        button(a, s, L"发送端（采集画面并发送）", CMD_ROLE_SENDER,
               sender ? C_SELECT : C_SURFACE2, true, sender, a.fBody.Get());
        selectionOutline(a, s, sender, C_PRIMARY_TEXT);
        button(a, r, L"接收端（显示画面）", CMD_ROLE_RECEIVER,
               !sender ? C_SELECT : C_SURFACE2, true, !sender, a.fBody.Get());
        selectionOutline(a, r, !sender, C_PRIMARY_TEXT);
        if (sender && a.newInstall) {
            button(a, scaled(a, 260, 374, 360, 44), L"发给 tflite 手机 · 保存并进入运行页",
                   CMD_WIZ_PHONE, C_PRIMARY);
            lineText(a, a.fSmall.Get(), L"默认专用 UDP。进入后填手机 IP、画面端口和模型边长。也可改选 NDI。", 260, 429, C_TEXT2);
        }
        lineText(a, a.fSmall.Get(), L"当前选择：" + std::wstring(sender ? L"发送端" : L"接收端") +
                 L"（给手机发画面选发送端，手机就是接收端）",
                 212, 468, C_PRIMARY_TEXT);
        lineText(a, a.fSmall.Get(), sender && a.newInstall ? L"两台电脑互传时点「下一步」，继续选择连接方式。" : L"下一步选择连接方式", 212, 498, C_TEXT2);
    } else if (a.wizardStep == 2) {
        lineText(a, a.fHead.Get(), L"2. 选择连接方式和使用的网卡", 212, 180, C_TEXT);
        // 标题在 dlg.top+84=180，协议按钮下移到 222，避免与标题/步骤点重叠。
        bool ether = a.text[W_PROTOCOL] != L"udp";
        D2D_RECT_F e = scaled(a, 220, 222, 320, 44);
        D2D_RECT_F u = scaled(a, 552, 222, 320, 44);
        button(a, e, L"ETHER 网线直连", CMD_PROTO_ETHER,
               ether ? C_SELECT : C_SURFACE2, true, ether, a.fBody.Get());
        selectionOutline(a, e, ether, C_PRIMARY_TEXT);
        button(a, u, L"UDP（推荐，有线 / Wi-Fi）", CMD_PROTO_UDP,
               !ether ? C_SELECT : C_SURFACE2, true, !ether, a.fBody.Get());
        selectionOutline(a, u, !ether, C_PRIMARY_TEXT);
        lineText(a, a.fSmall.Get(), ether ? L"网线直连：两台电脑都要安装 Npcap。请选择插着网线的网卡。"
                                          : L"给手机发画面选 UDP。选择联网的网卡，接收端 IPv4 填手机显示的地址。",
                 220, 276, C_TEXT2);
        const auto& adapters = a.wizardAdapters;
        const std::wstring selGuid = a.text[W_ADAPTER];
        float y = 298;  // 行高 40、间距 6；后续行 y=344/390/436。
        for (size_t i = 0; i < adapters.size() && i < 4; ++i) {
            const AdapterInfo& ad = adapters[i];
            D2D_RECT_F row = scaled(a, 220, static_cast<int>(y), 760, 40);
            std::wstring label = ad.name + L"  |  " + (ad.wifi ? L"Wi-Fi" : L"有线") +
                                 L"  |  " + std::to_wstring(ad.speed / 1000000ULL) + L" Mbps  |  " +
                                 (ether ? ad.mac : ad.ip);
            bool sel = selGuid == ad.guid;
            button(a, row, label, CMD_WIZ_ADAPTER + static_cast<int>(i),
                   sel ? C_PRIMARY : C_SURFACE2, true, sel, a.fSmall.Get());
            y += 46;
        }
        if (adapters.empty()) {
            lineText(a, a.fSmall.Get(), L"未检测到网卡，可在下方手动填写网卡 GUID。",
                     220, 298, C_WARNING);
        }
        // 输入区紧跟实际列表末尾，避免 2 行网卡时留下大段空白；
        // 4 行时 y=482，输入区 494 起，仍不会碰到底部 588 的按钮。
        const int inputY = static_cast<int>(y) + 12;
        if (wizardIsSender(a)) {
            lineText(a, a.fSmall.Get(), ether ? L"接收端 MAC" : L"接收端 IPv4",
                     220, static_cast<float>(inputY + 6), C_TEXT2);
            inputBox(a, scaled(a, 340, inputY, 280, 32), ether ? W_PEER_MAC : W_PEER_IP, L"接收地址", !a.wizardMsg.empty() && (ether ? !isValidMac(wideToUtf8(a.text[W_PEER_MAC])) : !isValidIpv4(wideToUtf8(a.text[W_PEER_IP]))));
        } else {
            lineText(a, a.fSmall.Get(), L"监听端口", 220, static_cast<float>(inputY + 6), C_TEXT2);
            int port = 0;
            inputBox(a, scaled(a, 320, inputY, 200, 32), W_LISTEN, L"监听端口", !a.wizardMsg.empty() && !parseInt(wideToUtf8(a.text[W_LISTEN]), 1, 65535, port));
        }
        lineText(a, a.fSmall.Get(), L"网卡 GUID（自动推荐，可手改）", 220,
                 static_cast<float>(inputY + 42), C_TEXT2);
        inputBox(a, scaled(a, 440, inputY + 36, 540, 32), W_ADAPTER, L"网卡 GUID");
    } else if (a.wizardStep == 3) {
        lineText(a, a.fHead.Get(), L"3. 设置画面和传输参数", 212, 180, C_TEXT);
        const int ids[] = {F_SENDER_PORT, F_CROP, F_FPS, F_QUALITY, F_PAYLOAD};
        const wchar_t* labels[] = {L"发送端口（和接收端一致）", L"画面尺寸（双方一致）", L"每秒帧数（0 为不限）", L"画质（70–100）", L"分片大小（普通网络填 1200）"};
        for (int i=0; i<5; ++i) {
            if (!wizardIsSender(a) && i != 1) continue;
            int y=220+i*54;
            lineText(a, a.fSmall.Get(), labels[i], 220, static_cast<float>(y+7), C_TEXT);
            const FieldDef& f=g_fields[ids[i]-1];
            inputBox(a, scaled(a, 560, y, 200, 34), ids[i], labels[i], !a.wizardMsg.empty() && !fieldValid(f,a.text[ids[i]]));
            lineText(a, a.fSmall.Get(), f.unit, 780, static_cast<float>(y+7), C_TEXT2);
        }
        lineText(a, a.fSmall.Get(), L"发给手机时，画面尺寸填模型宽度，发送端口填手机画面端口。", 220, 510, C_TEXT2);
    } else if (a.wizardStep == 4) {
        // 标题 fHead 在 y=180、高约 20；摘要整体下移，起点 216、每行 36。
        lineText(a, a.fHead.Get(), L"4. 检查并保存", 212, 180, C_TEXT);
        std::wstring proto = a.text[W_PROTOCOL] == L"udp" ? L"UDP（WiFi/路由器）" : L"ETHER（网线直连）";
        std::wstring role = wizardIsSender(a) ? L"发送端" : L"接收端";
        auto line = [&](int y, const std::wstring& k, const std::wstring& v) {
            lineText(a, a.fBody.Get(), k, 220, static_cast<float>(y), C_TEXT2);
            lineText(a, a.fBody.Get(), v, 400, static_cast<float>(y), C_TEXT);
        };
        line(216, L"角色", role);
        line(252, L"连接方式", proto);
        line(288, L"网卡 GUID", a.text[W_ADAPTER].empty() ? L"自动选择" : a.text[W_ADAPTER]);
        if (wizardIsSender(a)) {
            const bool udp=a.text[W_PROTOCOL]==L"udp";
            line(324, udp?L"接收端 IPv4":L"接收端 MAC", a.text[udp?W_PEER_IP:W_PEER_MAC]);
            line(360, L"尺寸与端口",a.text[F_CROP]+L" px  /  "+a.text[F_SENDER_PORT]);
        } else {
            line(324, L"监听端口", a.text[W_LISTEN]);
        }
        line(396, L"目标文件", guiConfigPath());
        D2D_RECT_F warn = scaled(a, 220, 420, 760, 96);
        box(rt, a.brush.Get(), warn, C_WARNBG, 6);
        outline(rt, a.brush.Get(), warn, C_WARNING);
        // 提示拆成两行短句，960 下按 9px 字体也不会挤出卡片右边界。
        lineText(a, a.fSmall.Get(),
                 wizardIsSender(a) && a.text[W_PROTOCOL]==L"udp" ? L"发给 tflite 手机端时，保存后在运行页选「专用 UDP（DXJP）」，核对地址再开始。" : L"保存后可在运行页点击“开始”。",
                 236, 428, C_WARNING);
        lineText(a, a.fSmall.Get(),
                 L"点击“取消”可返回当前配置。",
                 236, 456, C_WARNING);
        if (!a.wizardMsg.empty()) {
            lineText(a, a.fSmall.Get(), a.wizardMsg,
                     236, 484, C_WARNING);
        }
    }
    // 底部统一 footer：位于卡片内，距卡片左右各 32px；三个按钮同一基线。
    // 次操作在左（取消、上一步），主操作在右（下一步/保存并开始），从属关系清晰。
    box(rt, a.brush.Get(), scaled(a, 212, 574, 856, 1), C_BORDER, 0);
    button(a, scaled(a, 212, 588, 140, 44), L"取消", CMD_WIZ_CANCEL, C_SURFACE2);
    // 第 1 步“上一步”是空操作：禁用该按钮（灰色、不可点），不新增控件。
    bool canBack = a.wizardStep > 1;
    button(a, scaled(a, 368, 588, 140, 44), L"上一步", CMD_WIZ_BACK, C_SURFACE2, canBack);
    if (a.wizardStep < 4) {
        button(a, scaled(a, 908, 588, 160, 44), L"下一步", CMD_WIZ_NEXT, C_PRIMARY);
    } else {
        button(a, scaled(a, 908, 588, 160, 44), L"保存配置", CMD_WIZ_SAVE, C_PRIMARY);
    }
}

static void drawErrorModal(App& a) {
    ID2D1RenderTarget* rt = a.rt.Get();
    // 遮住底层页面并清空点击区域，避免错误弹窗打开时误触开始/停止。
    box(rt, a.brush.Get(),
        D2D1::RectF(0.0f, 0.0f, static_cast<float>(a.w), static_cast<float>(a.h)),
        D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.62f), 0);
    a.regions.clear();
    D2D_RECT_F m = scaled(a, 240, 164, 800, 472);
    card(a, m, L"");
    lineText(a, a.fTitle.Get(), a.lastError.what, m.left / a.sx + 24, m.top / a.sy + 20, C_TEXT);
    D2D_RECT_F text = D2D1::RectF(m.left + 24 * a.sx, m.top + 64 * a.sy,
                                 m.right - 24 * a.sx, m.bottom - 92 * a.sy);
    const std::wstring message = a.lastError.why + L"\n\n" + a.lastError.next;
    drawText(rt, a.fBody.Get(), a.brush.Get(), message, text, C_TEXT,
             DWRITE_TEXT_ALIGNMENT_LEADING, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    button(a, scaled(a, 264, 564, 180, 48), L"复制详情", CMD_COPY_ERROR, C_SURFACE2);
    button(a, scaled(a, 836, 564, 180, 48), L"知道了", CMD_CLOSE_ERROR, C_PRIMARY);
}

static std::wstring embeddedMarkdown(int id) {
    auto module = GetModuleHandleW(nullptr);
    auto resource = FindResourceW(module, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10));
    if (!resource) return {};
    auto data = static_cast<const char*>(LockResource(LoadResource(module, resource)));
    if (!data) return {};
    auto value = utf8ToWide(std::string(data, SizeofResource(module, resource)));
    value.erase(std::remove(value.begin(), value.end(), L'\r'), value.end());
    if (!value.empty() && value.front()==0xfeff) value.erase(0,1);
    return value;
}

static const std::vector<std::pair<std::wstring,std::wstring>>& guidePages() {
    static const auto pages=[] {
        std::vector<std::pair<std::wstring,std::wstring>> result;
        auto text=embeddedMarkdown(301);
        size_t start=0;
        while(text.compare(start,3,L"## ")==0){
            auto end=text.find(L'\n',start);
            if(end==std::wstring::npos) break;
            auto next=text.find(L"\n## ",end);
            result.emplace_back(text.substr(start+3,end-start-3),text.substr(end+1,next-end-1));
            if(next==std::wstring::npos) break;
            start=next+1;
        }
        return result;
    }();
    return pages;
}

static void openGuide(App& a,int page){
    const auto& pages=guidePages();
    if(page<0 || static_cast<size_t>(page)>=pages.size())return;
    const auto& entry=pages[page];
    showInfo(a,L"自动化使用说明   "+std::to_wstring(page+1)+L"/"+std::to_wstring(pages.size())+L"    "+entry.first,entry.second);
    a.guidePage=page;
}

static void drawInfoModal(App& a) {
    ID2D1RenderTarget* rt = a.rt.Get();
    box(rt, a.brush.Get(),
        D2D1::RectF(0.0f, 0.0f, static_cast<float>(a.w), static_cast<float>(a.h)),
        D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.62f), 0);
    a.regions.clear();
    if(a.guidePage>=0){
        card(a,scaled(a,210,128,860,534),L"");
        lineText(a,a.fTitle.Get(),a.infoTitle,238,151,C_TEXT);
        drawText(rt,a.fHead.Get(),a.brush.Get(),a.infoBody,scaled(a,238,198,804,378),C_TEXT,
                 DWRITE_TEXT_ALIGNMENT_LEADING,D2D1_DRAW_TEXT_OPTIONS_CLIP);
        button(a,scaled(a,238,596,115,40),L"上一页",CMD_HELP_PREV,C_SURFACE2,a.guidePage>0);
        button(a,scaled(a,365,596,115,40),L"下一页",CMD_HELP_NEXT,C_PRIMARY,
               static_cast<size_t>(a.guidePage+1)<guidePages().size());
        button(a,scaled(a,927,596,115,40),L"关闭",CMD_CLOSE_INFO,C_SURFACE2);
        return;
    }
    D2D_RECT_F m = scaled(a, 320, 150, 640, 460);
    card(a, m, L"");
    lineText(a, a.fTitle.Get(), a.infoTitle, m.left / a.sx + 24, m.top / a.sy + 20, C_TEXT);
    D2D_RECT_F text = D2D1::RectF(m.left + 24 * a.sx, m.top + 64 * a.sy,
                                 m.right - 24 * a.sx, m.bottom - 92 * a.sy);
    drawText(rt, a.fBody.Get(), a.brush.Get(), a.infoBody, text, C_TEXT2,
             DWRITE_TEXT_ALIGNMENT_LEADING, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    if (a.updateState == App::UpdateState::Available) {
        button(a, scaled(a, 552, 538, 180, 48), L"稍后", CMD_CLOSE_INFO, C_SURFACE2);
        button(a, scaled(a, 756, 538, 180, 48), L"去更新", CMD_UPDATE_OPEN, C_PRIMARY);
    } else {
        button(a, scaled(a, 756, 538, 180, 48), L"知道了", CMD_CLOSE_INFO, C_PRIMARY);
    }
}

struct TutorialTopic {
    const wchar_t* title;
    const wchar_t* body;
};

static constexpr TutorialTopic kTutorial[] = {
    {L"先从这里开始", L"一台电脑负责发送画面，另一台设备负责接收。用 UDP 时先启动接收端。用 NDI 时电脑先点「开始」，手机再搜索来源，选择 LanStream 并开始接收。\n\n两台电脑互传时，运行页选择「常规」。发给手机时，选择手机 APP 支持的模式。\n\n发给 tflite 手机端，请选「专用 UDP（DXJP）」或 NDI。选择专用 UDP 时自动分包，无需手填分片。"},
    {L"常规", L"适合两台安装 LanStream 的电脑。发送电脑选发送端，另一台选接收端。\n\n在设置中选择相同的连接方式。用 UDP 时，发送端填写接收电脑的 IPv4 地址，两边端口填一样。先启动接收端，再启动发送端。\n\n如果使用 ETHER，请看「ETHER 直连」。"},
    {L"专用 UDP（DXJP）", L"适合支持「专用 UDP」的手机 APP。让手机和电脑连接同一个路由器，手机打开 APP 的推理页并启动接收。\n\n电脑选择此模式，填写 APP 显示的手机 IPv4 和端口，再设置尺寸、画质和帧率，点击「开始」。\n\n裁剪宽度必须等于手机模型宽度。比如 320 × 320 模型就填 320。可先用画质 88、60 帧，确认能推理后再提高帧率。\n\n默认用 DXGI 常规。持续漏图时先试 DXGI 高刷，仍漏图再试 WGC。高刷可能增加系统唤醒，WGC 可能显示边框、增加延迟或降低游戏帧率。都发屏幕中心，遮住游戏的窗口也会入图。"},
    {L"OBS UDP", L"使用 tflite 时请选「专用 UDP（DXJP）」。以下步骤仅适用于支持 OBS UDP 的接收软件。先在接收软件中选择 OBS UDP 并启动接收。\n\n电脑运行页也选择「OBS UDP」，填写 APP 显示的手机 IPv4 和端口，设置尺寸、画质和帧率，然后点击「开始」。\n\n尺寸按接收软件的要求设置。"},
    {L"ETHER 直连", L"ETHER 适合两台电脑用网线直接连接。两边都要安装 Npcap，并以管理员身份运行程序。\n\n设置里选择各自接网线的网卡；发送端填写接收电脑网卡的 MAC 地址。先启动接收端，再启动发送端。\n\n普通路由器不会转发这种数据。拿不准时，建议先用普通 UDP。"},
    {L"巨型帧", L"巨型帧可以让网线一次传更多数据，但线路上的网卡和交换机都必须支持。普通网络不需要修改。\n\n在两台电脑的设备管理器中打开网卡属性，在「高级」里找到「巨型帧」或 Jumbo Packet，选择约 9 KB。若经过交换机，也要确认它支持并开启。\n\n诊断页确认链路支持后，才将分片改为 8000；不确定或没有画面时，改回 UDP 800。"},
    {L"没有画面或卡顿", L"先检查：一台发送、一台接收；接收端已启动；两边选择的协议一致。\n\nUDP：检查接收设备的 IP、端口及防火墙。手机要连接同一路由器，访客 Wi-Fi 可能阻止互通。ETHER：检查网卡、MAC、Npcap 和管理员权限。\n\n仍不正常时打开「诊断」。卡顿先降帧率或 JPEG 画质。手机推理时尺寸必须与模型一致。测帧率时请播放动态画面。"},
    {L"接收报错或频繁断联", L"先确认两端协议一致。每次只改一项，观察是否恢复。\n\n专用 UDP 会自动分包。先降低帧率，仍不稳定再降低 JPEG 画质，最低 70。保持模型尺寸不变。\n\n常规 UDP 可在设置中尝试分片 800。NDI 请先降低帧率，检查局域网连接，重新搜索来源。"},
    {L"原神AI 接收画面", nullptr},
    {L"NDI使用教程", nullptr},
};
static constexpr int kNdiTutorialTopic = static_cast<int>(ARRAYSIZE(kTutorial)) - 1;

static constexpr TutorialTopic kYunmengMethods[] = {
    {L"OBS UDP 直发",
     L"1、确认两台电脑的网络互通。在副机打开命令提示符，输入 ipconfig，查看正在使用的网卡的 IPv4 地址。分别记下发送电脑和副机的实际地址。\n\n"
     L"2、发送电脑打开 LanStream，选择发送端。在「运行 → 发射模式」选「OBS UDP」。「目标 IPv4」填副机的 IPv4 地址，端口填 12345，尺寸填 480，画质填 100，帧率填 240，点「开始」。\n\n"
     L"3、副机打开原神AI。在「设备配置 → 图像输入源」选「OBS 网络输入」，协议类型选 UDP，远程 IP 填发送电脑的 IPv4 地址，监听端口填 12345，点「启动线程」，确认显示「运行中」。\n\n"
     L"这条链路副机只需运行原神AI。OBS UDP 自动处理分包。"},
    {L"常规 UDP 转发",
     L"1、两台电脑打开同一版本的 LanStream。发送电脑在「设置」填角色 sender、协议 udp、目标 IPv4 为副机的 IPv4 地址、端口 12346、裁剪 480、帧率 240、质量 100、分片 800、UDP 原始模式 0。保存，在运行页选「常规」。\n\n"
     L"2、副机在「设置」填角色 receiver、协议 udp、监听端口 12346、裁剪 480、UDP 转发 IP 127.0.0.1、转发端口 12345，保存。点「打开配置目录」，关闭 LanStream，用记事本打开配置文件，在 [Receiver] 段加入或修改 udp_forward_format=obs，保存后重开。\n\n"
     L"3、先在副机 LanStream 点「开始」，再在发送电脑点「开始」。副机原神AI 选「OBS 网络输入 → UDP」，远程 IP 填发送电脑的 IPv4 地址，监听端口填 12345，点「启动线程」。\n\n"
     L"12346 用于两台 LanStream 之间传输，12345 用于副机上的原神AI。"},
    {L"ETHER 转发",
     L"1、两台电脑接好直连网线，安装 Npcap，管理员方式打开 LanStream。用设置页的向导分别选发送端、接收端和 ETHER，选实际插直连网线的网卡。副机在命令提示符输入 ipconfig /all，找到该网卡的「物理地址」。\n\n"
     L"2、发送电脑在「设置」填目标 MAC（格式 XX:XX:XX:XX:XX:XX），裁剪 480、帧率 240、质量 100、分片 800、UDP 原始模式 0。保存，在运行页选「常规」。\n\n"
     L"3、副机在「设置」填裁剪 480、UDP 转发 IP 127.0.0.1、转发端口 12345，保存。点「打开配置目录」，关闭 LanStream，用记事本在配置文件的 [Receiver] 段加入或修改 udp_forward_format=obs，保存后重开。\n\n"
     L"4、依次启动副机 LanStream、发送电脑 LanStream。副机原神AI 选「OBS 网络输入 → UDP」，远程 IP 填发送电脑的 IPv4 地址，监听端口填 12345，点「启动线程」。"},
};

static constexpr TutorialTopic kNdiTutorialMethods[] = {
    {L"NDI 直连",
     L"1、让两台电脑接入同一个局域网。主机安装官方 NDI 6 x64 Runtime，再打开 LanStream。\n\n"
     L"2、主机选「发送端」，在「运行 → 发射模式」选「NDI」。正方形尺寸填 480，帧率先填 60，点「开始」。画面稳定后可尝试 120 或 240。\n\n"
     L"3、副机打开原神AI。在「设备配置 → 图像输入源」选「NDI 网络输入」，在「NDI 源」选主机名后带（LanStream）的条目。带宽模式保留「最高质量」，点「启动线程」，确认显示「NDI 已连接」。副机只需运行原神AI。"},
    {L"NDI 转 OBS UDP",
     L"1、主机按「NDI 直连」前两步发射。480×480 转发先用 120 帧。副机也安装 NDI 6 x64 Runtime，打开 LanStream，选择「接收端」。\n\n"
     L"2、在副机 LanStream 的「运行」页点「NDI 接收 → 搜索 NDI 源」，选主机的 LanStream。点「OBS UDP 转发」，转发 IP 填 127.0.0.1，转发端口填 12345，裁剪宽度填 480，JPEG 画质填 100，点「开始」。\n\n"
     L"3、在原神AI 选「OBS 网络输入 → UDP」。远程 IP 填主机的 IPv4 地址，监听端口填 12345，点「启动线程」。127.0.0.1 是副机上的本机转发地址。"},
    {L"搜不到源或卡顿",
     L"1、确认主机已点「开始」并显示「运行中」。若提示找不到 Runtime，先从官方 https://ndi.link/NDIRedistV6 安装 x64 运行库，再重试。\n\n"
     L"2、确认两台电脑能在局域网互通，并在 Windows 防火墙中允许 LanStream 在所用网络上通信。重新打开副机的 NDI 源列表或点「搜索 NDI 源」。\n\n"
     L"3、切换链路前先终止原神AI 的线程。画面卡顿时先降到 60 帧复测。原神的 OBS 网络输入应选「OBS UDP 转发」；原神支持 NDI 时可优先直连。"},
};

static void drawTutorial(App& a) {
    box(a.rt.Get(), a.brush.Get(),
        D2D1::RectF(0, 0, static_cast<float>(a.w), static_cast<float>(a.h)),
        D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.62f), 0);
    a.regions.clear();
    card(a, scaled(a, 180, 100, 920, 600), L"使用教程");
    for (int i = 0; i < static_cast<int>(ARRAYSIZE(kTutorial)); ++i) {
        const bool selected = i == a.tutorialTopic;
        button(a, scaled(a, 208, 164 + 49 * i, 200, 41), kTutorial[i].title,
               CMD_TUTORIAL_TOPIC + i, selected ? C_PRIMARY : C_SURFACE2, true, selected);
    }
    const auto& topic = kTutorial[a.tutorialTopic];
    lineText(a, a.fTitle.Get(), topic.title, 440, 164, C_TEXT);
    const bool isNdi = a.tutorialTopic == kNdiTutorialTopic;
    const bool hasMethods = topic.body == nullptr;
    const wchar_t* body = topic.body;
    if (hasMethods) {
        const auto& methods = isNdi ? kNdiTutorialMethods : kYunmengMethods;
        const int active = isNdi ? a.ndiTutorialMethod : a.yunmengMethod;
        const int command = isNdi ? CMD_NDI_TUTORIAL_METHOD : CMD_YUNMENG_METHOD;
        for (int i = 0; i < static_cast<int>(ARRAYSIZE(methods)); ++i) {
            const bool selected = i == active;
            button(a, scaled(a, 440 + i * 182, 210, 170, 36), methods[i].title,
                   command + i, selected ? C_PRIMARY : C_SURFACE2, true, selected);
        }
        body = methods[active].body;
    }
    drawText(a.rt.Get(), a.fBody.Get(), a.brush.Get(), body,
             hasMethods ? scaled(a, 440, 254, 628, 292) : scaled(a, 440, 208, 628, 378), C_TEXT,
             DWRITE_TEXT_ALIGNMENT_LEADING, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    if (hasMethods) {
        drawText(a.rt.Get(), a.fBody.Get(), a.brush.Get(),
                 L"检查画面：线程启动后，点「推理设置」，勾选「显示推理窗口」。让主机播放动态画面，观察实时预览至少 2 分钟，确认画面持续更新，没有花屏、绿屏、明显偏色或卡住。",
                 scaled(a, 440, 549, 628, 68), C_PRIMARY_TEXT,
                 DWRITE_TEXT_ALIGNMENT_LEADING, D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
    if (a.tutorialTopic == 1 || a.tutorialTopic == 4) {
        button(a, scaled(a, 532, 530, 160, 46), L"点击下载Npcap", CMD_NPCAP_DOWNLOAD, C_PRIMARY);
        button(a, scaled(a, 714, 530, 160, 46), L"备用下载Npcap", CMD_NPCAP_BACKUP, C_SURFACE2);
    }
    button(a, scaled(a, 888, 626, 180, 48), L"关闭教程", CMD_TUTORIAL_CLOSE, C_SURFACE2);
}

static void drawScreenshotPage(App& a) {
    card(a, scaled(a, 20, 104, 1240, 610), L"后台截图");
    const bool running = a.engine.running();
    const bool desktop = running && a.screenshotOnly;
    lineText(a, a.fBody.Get(), L"保存目录", 42, 151, C_TEXT);
    lineText(a, a.fBody.Get(), L"截图间隔（毫秒）", 42, 229, C_TEXT);
    if (!running) {
        inputBox(a, scaled(a, 42, 180, 920, 34), F_SHOT_DIR, L"保存目录");
        inputBox(a, scaled(a, 42, 257, 150, 34), F_SHOT_INTERVAL, L"截图间隔");
    } else {
        lineText(a, a.fBody.Get(), a.text[F_SHOT_DIR].empty() ? L"截图" : a.text[F_SHOT_DIR], 42, 185, C_TEXT2);
        lineText(a, a.fBody.Get(), a.text[F_SHOT_INTERVAL], 42, 261, C_TEXT2);
    }
    const bool sender = a.cfg.isSender();
    const bool enabled = sender ? a.shotSender : a.shotReceiver;
    button(a, scaled(a, 42, 316, 222, 40),
           std::wstring(sender ? L"发射时保存：" : L"接收时保存：") + (enabled ? L"开启" : L"关闭"),
           sender ? CMD_SHOT_SENDER : CMD_SHOT_RECEIVER, enabled ? C_PRIMARY : C_SURFACE2, !running);
    lineText(a, a.fSmall.Get(), sender ? L"将编码前的裁剪画面以 PNG 保存到本机。"
                                      : L"将解码后的接收画面以 PNG 保存到本机。", 42, 373, C_TEXT2);
    lineText(a, a.fHead.Get(), L"独立全屏截图", 42, 419, C_TEXT);
    lineText(a, a.fSmall.Get(), L"原尺寸保存主显示器的 SDR 桌面。输入条件启用后，仅在有新鼠标或键盘活动时保存。", 42, 453, C_TEXT2);
    button(a, scaled(a, 42, 491, 480, 40), a.shotInput ? L"当前模式：在有新输入的前提下，再根据间隔时间来保存。"
                                                       : L"当前模式：只根据间隔时间来保存。",
           CMD_SHOT_INPUT, a.shotInput ? C_PRIMARY : C_SURFACE2, !running);
    button(a, scaled(a, 42, 568, 222, 42), L"保存截图设置", CMD_SHOT_SAVE, C_SURFACE2, !running);
    button(a, scaled(a, 280, 568, 222, 42), desktop ? L"停止独立截图" : L"开始独立截图",
           CMD_SHOT_START, desktop ? C_DANGER : C_PRIMARY, !running || desktop);
    button(a, scaled(a, 518, 568, 178, 42), L"打开截图目录", CMD_SHOT_OPEN_DIR, C_SURFACE2);
    button(a, scaled(a, 712, 568, 178, 42), L"打开日志目录", CMD_OPEN_LOGDIR, C_SURFACE2);
    if (running)
        lineText(a, a.fSmall.Get(), desktop ? L"正在后台截图。可最小化窗口。" : L"传输正在运行。停止后可修改截图设置。",
                 42, 634, C_TEXT2);
}

static bool automationPort(App& a, int field, int& port, AppError& err) {
    if (parseInt(wideToUtf8(a.text[field]), 1, 65535, port)) return true;
    const bool phone = field == F_AUTO_PORT;
    err.what = phone ? L"手机 MCP 端口无效" : L"电脑 MCP 端口无效";
    err.why = L"端口必须是 1–65535 的整数。";
    err.next = phone ? L"在手机「鼠标 → 模型与配置 → MCP 网关」查看端口，通常为 8765。不要填画面端口。"
                     : L"请检查第二行的电脑端口，默认 8791。";
    return false;
}

static bool saveAutomationSettings(App& a, AppError& err, bool explicitSave = false) {
    int phone = 0, desktop = 0;
    const bool validPhone = automationPort(a, F_AUTO_PORT, phone, err);
    const bool validDesktop = automationPort(a, F_AUTO_SRV_PORT, desktop, err);
    if (explicitSave && (!validPhone || !validDesktop)) return false;
    // A draft in the other row must not block a connection or overwrite saved settings.
    if (validPhone) {
        a.ini.set("Automation", "phone_host", wideToUtf8(a.text[F_AUTO_HOST]));
        a.ini.set("Automation", "phone_port", std::to_string(phone));
        a.ini.set("Automation", "phone_token", wideToUtf8(a.text[F_AUTO_TOKEN]));
    }
    if (validDesktop) {
        a.ini.set("Automation", "mcp_port", std::to_string(desktop));
        a.ini.set("Automation", "mcp_token", wideToUtf8(a.text[F_AUTO_SRV_TOKEN]));
    }
    a.ini.set("Automation", "target_image", wideToUtf8(a.text[F_AUTO_IMAGE]));
    if (!a.ini.save(err)) return false;
    return true;
}

static void browseTargetImage(App& a) {
    wchar_t file[MAX_PATH] = L"";
    const std::wstring current = a.text.count(F_AUTO_IMAGE) ? a.text[F_AUTO_IMAGE] : L"";
    if (!current.empty()) wcsncpy_s(file, current.c_str(), _TRUNCATE);
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = a.hwnd;
    ofn.lpstrFilter = L"图片\0*.png;*.jpg;*.jpeg;*.bmp;*.webp\0所有文件\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (GetOpenFileNameW(&ofn)) a.text[F_AUTO_IMAGE] = file;
}

static void drawAutomationPage(App& a) {
    using automation::Automation;
    card(a, scaled(a, 20, 104, 1240, 286), L"第一行连接手机 MCP 网关（通常 8765，非画面端口） · 第二行供电脑 AI 使用");
    lineText(a, a.fSmall.Get(), L"手机 IP", 42, 151, C_TEXT2);
    inputBox(a, scaled(a, 118, 144, 210, 30), F_AUTO_HOST, L"手机 IP");
    lineText(a, a.fSmall.Get(), L"网关", 342, 151, C_TEXT2);
    inputBox(a, scaled(a, 386, 144, 76, 30), F_AUTO_PORT, L"8765");
    lineText(a, a.fSmall.Get(), L"令牌", 478, 151, C_TEXT2);
    inputBox(a, scaled(a, 530, 144, 244, 30), F_AUTO_TOKEN, L"Token");
    button(a, scaled(a, 788, 144, 120, 30), L"连接手机", CMD_AUTO_CONNECT, C_PRIMARY);
    button(a, scaled(a, 918, 144, 120, 30), L"断开", CMD_AUTO_DISCONNECT, C_SURFACE2);
    button(a, scaled(a, 1048, 144, 190, 30), L"保存设置", CMD_AUTO_SAVE, C_SURFACE2);

    button(a,scaled(a,918,222,120,30),L"使用说明",CMD_HELP_AUTO,C_SURFACE2);
    button(a,scaled(a,1048,222,190,30),L"复制 AI 提示词",CMD_AGENT_COPY,C_PRIMARY);
    const std::wstring phone = utf8ToWide(a.automation.phoneSummary());
    lineText(a, a.fSmall.Get(), L"手机状态：" + phone + L"（收到工具 " +
             std::to_wstring(a.automation.toolCount()) + L" 个）", 42, 185,
             a.automation.phoneConnected() ? C_SUCCESS_TEXT : C_TEXT2);

    lineText(a, a.fSmall.Get(), L"电脑端口", 42, 229, C_TEXT2);
    inputBox(a, scaled(a, 118, 222, 90, 30), F_AUTO_SRV_PORT, L"MCP 端口");
    lineText(a, a.fSmall.Get(), L"令牌", 226, 229, C_TEXT2);
    inputBox(a, scaled(a, 278, 222, 300, 30), F_AUTO_SRV_TOKEN, L"MCP Token");
    button(a, scaled(a, 592, 222, 130, 30), L"启动服务", CMD_AUTO_SERVER_START, C_PRIMARY);
    button(a, scaled(a, 732, 222, 130, 30), L"停止服务", CMD_AUTO_SERVER_STOP, C_SURFACE2);
    lineText(a, a.fSmall.Get(), L"桌面 MCP：" + utf8ToWide(a.automation.serverUrl()), 42, 264,
             a.automation.serverRunning() ? C_SUCCESS_TEXT : C_TEXT2);
    lineText(a, a.fSmall.Get(), a.automation.serverRunning()
             ? L"空 Token 仅监听本机，设置 Token 后可用局域网联调。"
             : L"空 Token 仅监听本机，设置 Token 后可用局域网联调。", 42, 292, C_TEXT2);

    lineText(a, a.fSmall.Get(), L"\u9f20\u6807\u76d2\u5b50", 42, 326, C_TEXT);
    button(a, scaled(a, 132, 312, 96, 28), L"\u68c0\u6d4b", CMD_AUTO_MOUSE_SCAN, C_SURFACE2);
    button(a, scaled(a, 236, 312, 130, 28), L"\u8fde\u63a5 MAKCU", CMD_AUTO_MOUSE_CONNECT, C_PRIMARY);
    button(a, scaled(a, 374, 312, 76, 28), L"\u65ad\u5f00", CMD_AUTO_MOUSE_DISCONNECT, C_SURFACE2);
    button(a, scaled(a, 458, 312, 110, 28), L"\u6d4b\u8bd5\u53f3\u79fb", CMD_AUTO_MOUSE_TEST, C_SURFACE2);
    lineText(a, a.fSmall.Get(), a.automation.mouseSummary(), 578, 320, C_TEXT2);

    const bool flush=a.ini.get("Sender","gpu_flush","0")=="1";
    const bool busy=a.jobs && a.jobs->active();
    button(a,scaled(a,680,261,160,28),flush?L"GPU 提前提交：开":L"GPU 提前提交：关",
           CMD_GPU_FLUSH,flush?C_PRIMARY:C_SURFACE2,!busy && !a.engine.running());
    button(a,scaled(a,850,261,228,28),L"全部模型 × 画质 × 帧率",CMD_MATRIX,C_PRIMARY,!busy);
    button(a,scaled(a,1088,261,150,28),L"取消测试",CMD_MATRIX_STOP,C_SURFACE2,a.jobs && a.jobs->testRunning());
    const bool boost=a.ini.get("Sender","gpu_boost","0")=="1";
    button(a,scaled(a,680,294,200,26),boost?L"NVIDIA Boost：开":L"NVIDIA Boost：关",
           CMD_GPU_BOOST,boost?C_PRIMARY:C_SURFACE2,!busy && !a.engine.running());
    lineText(a,a.fSmall.Get(),L"UDP 每组 12 秒 · 报告 logs/matrix-*",893,298,C_TEXT2);
    const int baseY = 404;
    card(a, scaled(a, 20, baseY, 600, 340), L"测试图与鼠标校准");
    inputBox(a, scaled(a, 42, baseY + 44, 400, 30), F_AUTO_IMAGE, L"测试图片");
    button(a, scaled(a, 452, baseY + 44, 90, 30), L"浏览", CMD_AUTO_BROWSE, C_SURFACE2);
    button(a, scaled(a, 42, baseY + 86, 130, 30), L"打开测试图", CMD_AUTO_TARGET_OPEN, C_PRIMARY);
    button(a, scaled(a, 182, baseY + 86, 130, 30), L"关闭测试图", CMD_AUTO_TARGET_CLOSE, C_SURFACE2);
    button(a,scaled(a,326,baseY+86,254,30),L"一键调参 · 会移动鼠标",CMD_ADAPTIVE,C_PRIMARY);
    button(a, scaled(a, 42, baseY + 128, 96, 30), L"静止", CMD_AUTO_MOTION_STATIC, C_SURFACE2);
    button(a, scaled(a, 146, baseY + 128, 96, 30), L"跳跃", CMD_AUTO_MOTION_JUMP, C_SURFACE2);
    button(a, scaled(a, 250, baseY + 128, 96, 30), L"飘飞", CMD_AUTO_MOTION_FLY, C_SURFACE2);
    button(a, scaled(a, 354, baseY + 128, 96, 30), L"跑动", CMD_AUTO_MOTION_RUN, C_SURFACE2);
    button(a, scaled(a, 458, baseY + 128, 96, 30), L"综合", CMD_AUTO_MOTION_DRIFT, C_SURFACE2);
    button(a, scaled(a, 42, baseY + 170, 180, 30), L"校准鼠标盒子", CMD_AUTO_CALIBRATE, C_PRIMARY);
    lineText(a, a.fSmall.Get(), a.automation.calibrating() ? L"校准中…"
             : L"请先在手机关闭输出。校准时保持鼠标静止。", 42, baseY + 212, C_TEXT2);
    button(a,scaled(a,428,baseY+270,152,30),L"设备评估",CMD_ASSESS,C_PRIMARY);
    button(a,scaled(a,42,baseY+270,180,30),L"双帧率试调",CMD_KM_TUNE,C_PRIMARY);
    button(a,scaled(a,236,baseY+270,178,30),L"帧率预检",CMD_RATE_PLAN,C_SURFACE2);
    const automation::json::Value cal = a.automation.calibration();
    if (cal.at("ok").asBool(false)) {
        wchar_t line[256];
        swprintf_s(line, L"X %.3f px/单位  Y %.3f px/单位  残差 %.1f/%.1f%s",
                   cal.at("pixelsPerUnitX").asDouble(), cal.at("pixelsPerUnitY").asDouble(),
                   cal.at("residualX").asDouble(), cal.at("residualY").asDouble(),
                   cal.at("acceleration").asBool(false) ? L"  有加速" : L"");
        lineText(a, a.fSmall.Get(), line, 42, baseY + 238, C_SUCCESS_TEXT);
    }

    lineText(a, a.fSmall.Get(), L"预检、评估先停推理。试调、闭环和松键只测类别 2。F1 停止。", 42, baseY + 315, C_TEXT2);

    card(a, scaled(a, 640, baseY, 620, 340), L"自动调参 ·「试调并推荐」需先启动手机推理");
    button(a, scaled(a, 662, baseY + 44, 140, 32), L"试调并推荐", CMD_AUTO_TUNE_START, C_PRIMARY,
           !a.automation.tuning());
    button(a, scaled(a, 812, baseY + 44, 140, 32), L"停止本组试调", CMD_AUTO_TUNE_STOP, C_SURFACE2,
           a.automation.tuning());
    button(a,scaled(a,966,baseY+44,137,32),L"双档闭环",CMD_BENCH,C_PRIMARY);
    button(a,scaled(a,1110,baseY+44,130,32),L"实体松键",CMD_RELEASE_CHECK,C_SURFACE2);
    button(a,scaled(a,236,baseY+170,142,30),L"连接 KMBoxNet",CMD_KM,C_PRIMARY);
    button(a,scaled(a,388,baseY+170,166,30),L"240 FPS 吞吐",CMD_RATE,C_SURFACE2);
    button(a,scaled(a,968,baseY+87,265,28),L"三模式对照 · 随主屏",CMD_MODES,C_SURFACE2);
    const automation::json::Value tune = a.automation.tuningStatus();
    const auto phase=tune.at("phase").asString("idle");
    std::wstring summary=phase=="starting"?L"正在检查手机":phase=="running"?L"正在试调":
        phase=="failed"?L"试调失败，请看下方日志":phase=="stopped"?L"已停止，未发送":
        phase=="partial"?L"部分失败，仅供参考，未发送":
        phase=="done"?(tune.at("storedOnPhone").asBool()?L"手机已保存，待确认应用":L"手机未确认保存，请查日志"):L"等待开始";
    if(phase=="running")summary+=L"  "+std::to_wstring(tune.at("progress").asInt(0))+L"/"+std::to_wstring(tune.at("total").asInt(0));
    lineText(a,a.fSmall.Get(),summary,662,baseY+90,C_TEXT2);
    if (tune.at("bestOk").asBool(false)) {
        const automation::json::Value& best = tune.at("best");
        wchar_t line[256];
        swprintf_s(line, L"倍率 %.2f  半径比例 %.2f  单次上限 %.0f  KP %.2f  KD %.3f",
                   best.at("sens").asDouble(), best.at("range").asDouble(),
                   best.at("outputMax").asDouble(), best.at("kp").asDouble(), best.at("kd").asDouble());
        lineText(a, a.fSmall.Get(), line, 662, baseY + 118, C_TEXT);
        swprintf_s(line, L"平均误差 %.1f px  P95 %.1f  越过目标 %.1f  评分 %.1f",
                   tune.at("bestMeanError").asDouble(), tune.at("bestP95Error").asDouble(),
                   tune.at("overshoot").asDouble(), tune.at("bestScore").asDouble());
        lineText(a, a.fSmall.Get(), line, 662, baseY + 146, C_SUCCESS_TEXT);
    }
    lineText(a, a.fHead.Get(), L"最近日志", 662, baseY + 186, C_TEXT);
    std::wstring log = a.automation.logs(6);
    float y = static_cast<float>(baseY + 214);
    std::size_t start = 0;
    while (start < log.size() && y < static_cast<float>(baseY + 330)) {
        const std::size_t end = log.find(L'\n', start);
        const std::wstring line = log.substr(start, end == std::wstring::npos ? std::wstring::npos
                                                                             : end - start);
        if (!line.empty()) lineText(a, a.fSmall.Get(), line, 662, y, C_TEXT2);
        if (end == std::wstring::npos) break;
        start = end + 1;
        y += 18.0f;
    }
}

static void render(App& a) {
    a.regions.clear();
    ID2D1RenderTarget* rt = a.rt.Get();
    rt->BeginDraw();
    rt->Clear(C_CANVAS);
    drawTopBar(a);
    drawTabs(a);
    if (a.tab == 0) drawRunPage(a);
    else if (a.tab == 1) drawDiagPage(a);
    else if (a.tab == 3) drawScreenshotPage(a);
    else if (a.tab == 4) drawAutomationPage(a);
    else drawSettingsPage(a);
    drawStatusBar(a);
    if (a.wizardActive) drawWizard(a);
    if (a.errorModal) drawErrorModal(a);
    else if (a.tutorialTopic >= 0) drawTutorial(a);
    else if (a.infoModal) drawInfoModal(a);
    rt->EndDraw();
}

// ---------- 向导逻辑 ----------
// 向导错误同样走五字段结构，避免裸 MessageBox。
static void showWizardError(App& a, const std::wstring& code) {
    AppError e;
    e.what = L"向导填写的配置暂不可用";
    e.why = a.wizardMsg;
    e.next = a.wizardStep <= 3 ? L"点“知道了”关闭提示，修改红框中的内容，再点“下一步”。" : L"点“知道了”，再点“上一步”返回修改。";
    e.detail = L"当前步骤=" + std::to_wstring(a.wizardStep) + L"/4";
    e.code = code;
    showError(a, e);
}

// 向导待定角色：只在向导内部使用，取消/返回不改已保存配置，完成才写 [App] role。
static bool wizardIsSender(const App& a) {
    auto it = a.text.find(W_ROLE);
    return (it == a.text.end() || it->second.empty())
        ? a.cfg.isSender() : it->second == L"sender";
}

static void wizardApply(App& a) {
    // 完成前再校验一次，防止跳过第二步校验（如直接点“完成”）。
    {
        std::wstring proto = a.text[W_PROTOCOL].empty() ? L"ether" : a.text[W_PROTOCOL];
        bool sender = wizardIsSender(a);
        if (sender) {
            if (proto == L"udp" && !isValidIpv4(wideToUtf8(a.text[W_PEER_IP]))) {
                a.wizardMsg = L"对端 IP 不合法；返回上一步填写合法 IPv4。";
                showWizardError(a, L"WIZ_IP_INVALID"); return;
            }
            if (proto != L"udp" && !isValidMac(wideToUtf8(a.text[W_PEER_MAC]))) {
                a.wizardMsg = L"ETHER 直连需要对端 MAC；返回上一步填写。";
                showWizardError(a, L"WIZ_MAC_INVALID"); return;
            }
        } else {
            int p = 0;
            std::wstring listen = a.text[W_LISTEN].empty() ? L"4456" : a.text[W_LISTEN];
            if (!parseInt(wideToUtf8(listen), 1, 65535, p)) {
                a.wizardMsg = L"监听端口需在 1-65535 之间。";
                showWizardError(a, L"WIZ_PORT_INVALID"); return;
            }
        }
    }
    const int wizardFields[] = {F_SENDER_PORT, F_CROP, F_FPS, F_QUALITY, F_PAYLOAD};
    for (int id : wizardFields) {
        if (!wizardIsSender(a) && id != F_CROP) continue;
        const FieldDef& f = g_fields[id-1];
        if (!fieldValid(f, a.text[id])) { a.wizardStep=3; a.wizardMsg=std::wstring(f.label)+L"不能为空，范围为 "+f.unit+L"。请修改红框。"; showWizardError(a,L"WIZ_PARAMETER_INVALID"); return; }
    }
    AppError err;
    ConfigData cfg = a.cfg;
    cfg.crop = _wtoi(a.text[F_CROP].c_str());
    if (wizardIsSender(a)) { cfg.port=_wtoi(a.text[F_SENDER_PORT].c_str()); cfg.fps=_wtoi(a.text[F_FPS].c_str()); cfg.quality=ether_stream::jpegQuality(_wtoi(a.text[F_QUALITY].c_str())); cfg.maxPayload=_wtoi(a.text[F_PAYLOAD].c_str()); }
    cfg.role = wizardIsSender(a) ? "sender" : "receiver";
    cfg.senderProtocol = wideToUtf8(a.text[W_PROTOCOL].empty() ? L"ether" : a.text[W_PROTOCOL]);
    cfg.receiverProtocol = cfg.senderProtocol;
    if (wizardIsSender(a)) {
        cfg.udpDxjp = false;
        cfg.ndi = false;
        if (cfg.udpRawChunked) cfg.udpRaw = 0;
        cfg.udpRawChunked = false;
    }
    cfg.adapterGuid = wideToUtf8(a.text[W_ADAPTER]);
    if (wizardIsSender(a)) {
        cfg.targetIp = wideToUtf8(a.text[W_PEER_IP]);
        cfg.targetMac = wideToUtf8(a.text[W_PEER_MAC]);
    } else {
        cfg.listenPort = _wtoi(a.text[W_LISTEN].empty() ? L"4456" : a.text[W_LISTEN].c_str());
    }
    cfg.writeTo(a.ini);
    if (!a.ini.save(err)) {
        a.wizardMsg = err.what;
        showError(a, err);
        return;
    }
    a.cfg.readFrom(a.ini);
    a.newInstall = false;
    a.preview.reset();  // 向导完成后角色/配置可能改变，避免沿用旧映射
    syncTextFromConfig(a);
    a.wizardActive = false;
    a.wizardStep = 0;
    a.tab = 0;
    guiLog(L"向导保存配置 " + guiConfigPath() + L"（角色=" +
           (cfg.isSender() ? L"sender" : L"receiver") + L"）");
    InvalidateRect(a.hwnd, nullptr, FALSE);
}

static void updateWizardAdapters(App& a) {
    const bool ether = a.text[W_PROTOCOL] == L"ether";
    a.wizardAdapters = listSystemAdapters();
    auto& adapters = a.wizardAdapters;
    adapters.erase(std::remove_if(adapters.begin(), adapters.end(), [ether](const AdapterInfo& ad) {
        return !ad.up || (ether ? ad.wifi : ad.ip.empty());
    }), adapters.end());
    if (ether && a.text[W_ADAPTER].empty() && !adapters.empty())
        a.text[W_ADAPTER] = adapters.front().guid;
}

static void wizardNext(App& a) {
    if (a.wizardStep == 1) {
        if (a.text[W_ROLE].empty()) {
            a.wizardMsg = L"请先选择角色。发送端和接收端必须明确。";
            showWizardError(a, L"WIZ_ROLE_REQUIRED"); return;
        }
        // 角色仅存于 a.text[W_ROLE]（待定），此时不写 a.cfg.role；
        // 只有向导完成（wizardApply）才真正写 [App] role。
        a.wizardStep = 2;
        if (a.text[W_PROTOCOL] != L"ether" && a.text[W_PROTOCOL] != L"udp")
            a.text[W_PROTOCOL] = L"udp";
        if (a.text[W_LISTEN].empty()) a.text[W_LISTEN] = L"4456";
        updateWizardAdapters(a);
    } else if (a.wizardStep == 2) {
        bool ok = true;
        if (wizardIsSender(a)) {
            bool isUdp = a.text[W_PROTOCOL] == L"udp";
            // UDP 需要合法对端 IP；ETHER 直连按 MAC 发送，不强制要求对端 IP。
            // 之前 ETHER 也强制校验 IP，导致只有 MAC 的直连环境无法完成向导。
            if (isUdp && !isValidIpv4(wideToUtf8(a.text[W_PEER_IP]))) {
                a.wizardMsg = L"接收端 IP 没填或格式不对。请在接收电脑的向导中选择正在联网的网卡，抄下显示的 IP，填到这里，例如 192.168.1.34。";
                ok = false;
            }
            if (!isUdp && !isValidMac(wideToUtf8(a.text[W_PEER_MAC]))) {
                a.wizardMsg = L"接收端 MAC 没填或格式不对。请在接收电脑的向导中选择 ETHER，找到插着网线的网卡，抄下显示的 MAC，填到这里，例如 00:11:22:33:44:55。";
                ok = false;
            }
        } else {
            int p = 0;
            if (!parseInt(wideToUtf8(a.text[W_LISTEN]), 1, 65535, p)) {
                a.wizardMsg = L"接收端口不能为空，必须填写 1 到 65535 的数字。可填写 4456，并让发送端使用相同端口。";
                ok = false;
            }
        }
        if (!ok) {
            // wizardMsg 只在第 3 步绘制；此处必须弹窗，否则第 2 步用户看不到原因。
            showWizardError(a, L"WIZ_STEP2_INVALID");
            InvalidateRect(a.hwnd, nullptr, FALSE);
            return;
        }
        a.wizardMsg.clear();
        a.wizardStep = 3;
    } else if (a.wizardStep == 3) {
        const int ids[] = {F_SENDER_PORT, F_CROP, F_FPS, F_QUALITY, F_PAYLOAD};
        for (int id : ids) {
            if (!wizardIsSender(a) && id != F_CROP) continue;
            const FieldDef& f=g_fields[id-1];
            if (!fieldValid(f,a.text[id])) { a.wizardMsg=std::wstring(f.label)+L"不能为空，范围为 "+f.unit+L"。请修改红框。"; showWizardError(a,L"WIZ_PARAMETER_INVALID"); InvalidateRect(a.hwnd,nullptr,FALSE); return; }
        }
        a.wizardMsg.clear(); a.wizardStep=4;
    }
    InvalidateRect(a.hwnd, nullptr, FALSE);
}

// 旧的 copyTextToClipboard 已由 gui.cpp::copyToClipboard(text, AppError*) 替代；
// 失败时统一返回五字段错误，避免“失败但无原因”。
// 启动前用 GUI 已知的网卡表复核 MTU：配置可能在向导之后被手改，
// 不能只依赖 check_config.ps1；这里直接拦住必然失败的 8034/8028 字节帧。
static std::wstring adapterGuidBody(const std::wstring& s) {
    size_t l = s.find(L'{');
    size_t r = s.find(L'}', l == std::wstring::npos ? 0 : l + 1);
    std::wstring g = (l != std::wstring::npos && r != std::wstring::npos && r > l)
                         ? s.substr(l + 1, r - l - 1) : s;
    std::transform(g.begin(), g.end(), g.begin(), ::towupper);
    return g;
}

static const AdapterInfo* adapterForConfig(const ConfigData& cfg,
                                           std::vector<AdapterInfo>& cache) {
    cache = listSystemAdapters();
    const std::wstring want = adapterGuidBody(utf8ToWide(cfg.adapterGuid));
    if (!want.empty()) {
        for (const auto& ad : cache)
            if (adapterGuidBody(ad.guid) == want) return &ad;
        return nullptr;
    }
    // 空 GUID：UDP 发送端用目标 IP 的路由查实际出口网卡；
    // ETHER 没有 IP 可查，交给引擎/脚本按自动选卡处理。
    if (cfg.isSender() && cfg.activeProtocol() == "udp" && isValidIpv4(cfg.targetIp)) {
        DWORD idx = 0;
        IN_ADDR addr{};
        addr.S_un.S_addr = inet_addr(cfg.targetIp.c_str());
        if (::GetBestInterface(addr.S_un.S_addr, &idx) == NO_ERROR) {
            for (const auto& ad : cache)
                if (ad.ifIndex == idx) return &ad;
        }
    }
    return nullptr;
}

static bool savePhoneSettings(App& a, AppError& err) {
    const bool usePhone = a.phoneMode != PhoneMode::Standard;
    const bool ndi = a.phoneMode == PhoneMode::Ndi;
    if (!a.cfg.isSender() || (!usePhone && phoneModeFromConfig(a.cfg) == PhoneMode::Standard))
        return true;

    IniStore updated = a.ini;
    if (usePhone && phoneModeFromConfig(a.cfg) == PhoneMode::Standard) {
        updated.set("Sender", "standard_protocol", a.cfg.senderProtocol);
        updated.set("Sender", "standard_target_ip", a.cfg.targetIp);
        updated.set("Sender", "standard_port", std::to_string(a.cfg.port));
        updated.set("Sender", "standard_quality", std::to_string(a.cfg.quality));
        updated.set("Sender", "standard_udp_raw", std::to_string(a.cfg.udpRaw));
    }
    if (usePhone) {
        for (int id : kPhoneFields) {
            if (ndi && id != F_CROP && id != F_FPS) continue;
            for (const FieldDef& field : g_fields) {
                if (field.id != id) continue;
                const std::wstring& value = a.text[id];
                if (fieldValid(field, value) && (!ndi || id != F_FPS || _wtoi(value.c_str()) > 0) &&
                    (id != F_TARGET_IP || (!value.empty() && value != L"0.0.0.0"))) break;
                err = {L"发射参数有误",
                       L"请检查「" + std::wstring(field.label) + L"」的值。",
                       id == F_TARGET_IP ? L"填写手机 APP 显示的 IPv4 地址，例如 192.168.1.34。"
                                        : L"允许范围为 " + std::wstring(ndi && id == F_FPS ? L"1-1000" : field.unit) + L"。",
                       L"当前值：" + value, L"PHONE_CONFIG_INVALID"};
                return false;
            }
        }
        if (!ndi) {
            updated.set("Sender", "protocol", "udp");
            updated.set("Sender", "target_ip", wideToUtf8(a.text[F_TARGET_IP]));
            updated.set("Sender", "port", wideToUtf8(a.text[F_SENDER_PORT]));
            updated.set("Sender", "quality", std::to_string(ether_stream::jpegQuality(_wtoi(a.text[F_QUALITY].c_str()))));
        }
        updated.set("Sender", "crop", wideToUtf8(a.text[F_CROP]));
        updated.set("Sender", "fps", wideToUtf8(a.text[F_FPS]));
    } else {
        const auto cfg = selectedConfig(a);
        updated.set("Sender", "protocol", cfg.senderProtocol);
        updated.set("Sender", "target_ip", cfg.targetIp);
        updated.set("Sender", "port", std::to_string(cfg.port));
        updated.set("Sender", "quality", std::to_string(cfg.quality));
        updated.set("Sender", "udp_raw", std::to_string(cfg.udpRaw));
    }
    const bool obs = a.phoneMode == PhoneMode::Obs;
    updated.set("Sender", "ndi", ndi ? "1" : "0");
    updated.set("Sender", "udp_dxjp", a.phoneMode == PhoneMode::Dxjp ? "1" : "0");
    if (usePhone) updated.set("Sender", "udp_raw", obs ? "1" : "0");
    updated.set("Sender", "udp_raw_chunked", obs ? "1" : "0");
    if (!updated.save(err)) return false;
    a.ini = std::move(updated);
    a.cfg.readFrom(a.ini);
    syncTextFromConfig(a);
    return true;
}

static bool saveNdiReceiverSettings(App& a, AppError& err) {
    if (a.cfg.isSender() || (!a.ndiReceivePanel && a.cfg.receiverProtocol != "ndi")) return true;
    IniStore updated = a.ini;
    if (a.ndiReceivePanel) {
        if (a.ndiSource.empty()) {
            err = {L"未选择 NDI 源", L"接收端需要一个在线画面源。", L"点击「搜索 NDI 源」，在结果中选择来源。", L"", L"NDI_SOURCE_REQUIRED"};
            return false;
        }
        for (const auto& field : g_fields) {
            if (field.id != F_FWD_IP && field.id != F_FWD_PORT && field.id != F_CROP && field.id != F_QUALITY) continue;
            const auto& value = a.text[field.id];
            if (fieldValid(field, value) && (field.id != F_FWD_IP || (!value.empty() && value != L"0.0.0.0")) &&
                (field.id != F_FWD_PORT || _wtoi(value.c_str()) > 0)) continue;
            err = {L"转发参数无效", std::wstring(field.label) + L"的值不符合要求。",
                   field.id == F_FWD_IP ? L"填接收软件所在电脑的 IPv4，同机用 127.0.0.1。" :
                       L"请核对输入范围和监听端口。", value, L"NDI_FORWARD_CONFIG"};
            return false;
        }
        if (a.cfg.receiverProtocol != "ndi") {
            updated.set("Receiver", "previous_protocol", a.cfg.receiverProtocol);
            updated.set("Receiver", "previous_forward_ip", a.cfg.forwardIp);
            updated.set("Receiver", "previous_forward_port", std::to_string(a.cfg.forwardPort));
            updated.set("Receiver", "previous_forward_format", a.ini.get("Receiver", "udp_forward_format", "jpeg"));
        }
        updated.set("Receiver", "protocol", "ndi");
        updated.set("Receiver", "ndi_source", a.ndiSource);
        updated.set("Receiver", "udp_forward_format", a.ndiObs ? "obs" : "lstr");
        updated.set("Receiver", "udp_forward_ip", wideToUtf8(a.text[F_FWD_IP]));
        updated.set("Receiver", "udp_forward_port", wideToUtf8(a.text[F_FWD_PORT]));
        updated.set("Sender", "crop", wideToUtf8(a.text[F_CROP]));
        updated.set("Sender", "quality", std::to_string(ether_stream::jpegQuality(_wtoi(a.text[F_QUALITY].c_str()))));
    } else {
        updated.set("Receiver", "protocol", a.ini.get("Receiver", "previous_protocol", "udp"));
        updated.set("Receiver", "udp_forward_ip", a.ini.get("Receiver", "previous_forward_ip", a.cfg.forwardIp));
        updated.set("Receiver", "udp_forward_port", a.ini.get("Receiver", "previous_forward_port", std::to_string(a.cfg.forwardPort)));
        updated.set("Receiver", "udp_forward_format",
                    a.ini.get("Receiver", "previous_forward_format", a.ini.get("Receiver", "udp_forward_format", "jpeg")));
    }
    if (!updated.save(err)) return false;
    a.ini = std::move(updated);
    a.cfg.readFrom(a.ini);
    syncTextFromConfig(a);
    return true;
}

static void startEngine(App& a) {
    a.screenshotOnly = false;
    AppError err;
    if (!a.ini.exists()) {
        err.what = L"找不到配置文件";
        err.why = L"程序目录没有 config.ini，无法确定角色与连接参数。";
        err.next = L"到设置页点“重新运行向导”，或把 config.ini 放到 " + guiConfigPath();
        err.detail = L"路径=" + guiConfigPath();
        err.code = L"CONFIG_MISSING";
        showError(a, err); return;
    }
    if (a.cfg.role != "sender" && a.cfg.role != "receiver") {
        err.what = L"角色配置无效";
        err.why = L"[App] role 既不是 sender 也不是 receiver。";
        err.next = L"到设置页改角色，或重新运行向导。文件：" + guiConfigPath();
        err.detail = L"当前值=" + utf8ToWide(a.cfg.role);
        err.code = L"CONFIG_ROLE_INVALID";
        showError(a, err); return;
    }
    if (!savePhoneSettings(a, err)) { showError(a, err); return; }
    if (!saveNdiReceiverSettings(a, err)) { showError(a, err); return; }
    if (!(a.cfg.isSender() && a.cfg.ndi) && a.cfg.activeProtocol() == "ether" && !isProcessElevated()) {
        err.what = L"需要管理员权限";
        err.why = L"ETHER 模式要打开网卡收发原始以太网帧，普通权限无法访问 Npcap。";
        err.next = L"右键 LanStream.exe，选择“以管理员身份运行”；或把连接方式改成 UDP（WiFi/路由器）。";
        err.detail = L"当前协议=ETHER；当前权限=普通用户";
        err.code = L"ADMIN_REQUIRED";
        showError(a, err); return;
    }
    if (a.cfg.isSender() && a.phoneMode == PhoneMode::Standard && a.cfg.maxPayload >= 64 && a.cfg.maxPayload <= 9000) {
        std::vector<AdapterInfo> cache;
        const AdapterInfo* ad = adapterForConfig(a.cfg, cache);
        if (ad && ad->mtu > 0) {
            const auto overhead = ether_stream::fragmentMtuOverhead(a.cfg.activeProtocol() == "udp");
            const auto need = static_cast<unsigned long>(a.cfg.maxPayload) + overhead;
            if (need > ad->mtu) {
                err.what = L"分片超过网卡 MTU";
                err.why = L"当前 max_payload=" + std::to_wstring(a.cfg.maxPayload) +
                    L" 字节，加上协议头后需要 " + std::to_wstring(need) + L" 字节，超过网卡 MTU " +
                    std::to_wstring(ad->mtu) + L" 字节。";
                if (ad->mtu >= overhead + 64) {
                    err.next = L"在设置页把“分片大小”改为 " + std::to_wstring(ad->mtu - overhead) +
                        L" 字节或更小。使用巨型帧时请确认链路两端均已开启。";
                } else {
                    err.next = L"在设置页选择 MTU 更大的网卡，或恢复当前网卡的默认 MTU。";
                }
                err.detail = L"网卡=" + ad->name + L"；配置 GUID=" + utf8ToWide(a.cfg.adapterGuid) +
                    L"；MTU=" + std::to_wstring(ad->mtu) + L"；需要=" + std::to_wstring(need);
                err.code = L"CFG_MTU";
                showError(a, err); return;
            }
        }
    }
    std::wstring role = a.cfg.isSender() ? L"sender" : L"receiver";
    // 单 exe 自派生：引擎就是本进程的可执行文件，由 EngineProcess::start 自行校验并派生，
    // 旧版 sender.exe/receiver.exe 存在性检查已移除。
    if (!a.engine.start(role, guiConfigPath(), err)) { showError(a, err); return; }
    a.jobs->manual=true;
    a.engineStarted = true;
    a.engineExitHandled = false;
    a.exitCodeKnown = false;
    InvalidateRect(a.hwnd, nullptr, FALSE);
}

static void stopEngine(App& a) {
    AppError err;
    a.jobs->manual=false;
    a.engineStarted = false;
    a.engineExitHandled = true;
    if (!a.engine.stop(err)) showError(a, err);
    // 引擎停止后旧 SHM 映射/位图不再有效，必须主动释放，
    // 否则 receiver 退出后 GUI 仍持有旧句柄与半帧画面。
    a.preview.reset();
    a.lastExitCode = a.engine.exitCode();
    a.exitCodeKnown = true;
    a.engine.refreshLog();
    InvalidateRect(a.hwnd, nullptr, FALSE);
}

static void updateHzBox(App& a) {
    if (!a.hzboxProcess) return;
    if (WaitForSingleObject(a.hzboxProcess, 0) == WAIT_OBJECT_0) {
        CloseHandle(a.hzboxProcess);
        a.hzboxProcess = nullptr;
        a.hzboxPid = 0;
        a.hzboxClosePending = false;
        return;
    }
    if (!a.hzboxClosePending) return;
    for (HWND window = FindWindowW(L"HzBoxWindow", nullptr); window;
         window = FindWindowExW(nullptr, window, L"HzBoxWindow", nullptr)) {
        DWORD pid = 0;
        GetWindowThreadProcessId(window, &pid);
        if (pid == a.hzboxPid) {
            PostMessageW(window, WM_CLOSE, 0, 0);
            break;
        }
    }
}

static bool saveScreenshotSettings(App& a, AppError& err) {
    int intervalMs = 0;
    const auto& folder = a.text[F_SHOT_DIR];
    if (!parseInt(wideToUtf8(a.text[F_SHOT_INTERVAL]), 1, 86400000, intervalMs)) {
        err = {L"截图间隔无效", L"间隔必须是 1 至 86400000 毫秒的整数。", L"修改截图间隔后重试。", L"", L"SHOT_INTERVAL"};
        return false;
    }
    if (folder.find_first_of(L";#\"\r\n") != std::wstring::npos) {
        err = {L"截图目录无效", L"目录包含配置文件无法保存的字符。", L"填写不含引号、分号或井号的目录。", L"", L"SHOT_DIRECTORY"};
        return false;
    }
    IniStore updated = a.ini;
    const auto directory = screenshot::directoryPath(guiConfigPath(), wideToUtf8(folder)).wstring();
    updated.set("Screenshot", "directory", wideToUtf8(directory));
    updated.set("Screenshot", "interval_ms", std::to_string(intervalMs));
    updated.set("Screenshot", "sender", a.shotSender ? "1" : "0");
    updated.set("Screenshot", "receiver", a.shotReceiver ? "1" : "0");
    updated.set("Screenshot", "input_only", a.shotInput ? "1" : "0");
    if (!updated.save(err)) return false;
    a.ini = std::move(updated);
    a.text[F_SHOT_DIR] = directory;
    return true;
}

static void handleCommand(App& a, int id) {
    if(id==CMD_HELP_AUTO){openGuide(a,0);return;}
    if(id==CMD_HELP_NEXT || id==CMD_HELP_PREV){
        openGuide(a,a.guidePage+(id==CMD_HELP_NEXT?1:-1));return;
    }
    if(id==CMD_CLOSE_INFO && a.guidePage>=0){
        a.infoModal=false;a.guidePage=-1;a.infoBody.clear();a.infoTitle.clear();return;
    }
    if(id==CMD_AGENT_COPY){
        int port=a.automation.serverPort();
        if(!a.automation.serverRunning() && !parseInt(wideToUtf8(a.text[F_AUTO_SRV_PORT]),1,65535,port)){
            setNotice(a,L"请先填写有效的桌面 MCP 端口");return;
        }
        auto prompt=embeddedMarkdown(302);
        auto pos=prompt.find(L"{{URL}}");
        if(pos==std::wstring::npos){setNotice(a,L"提示词资源不可用");return;}
        prompt.replace(pos,7,L"http://127.0.0.1:"+std::to_wstring(port)+L"/mcp");
        AppError err;
        if(copyToClipboard(prompt,&err))setNotice(a,L"已复制本机 MCP 配置提示词，不含令牌");
        else showError(a,err);
        return;
    }
    if(id==CMD_MATRIX_STOP && a.jobs){a.jobs->cancelFromGui();return;}
    if(a.jobs && a.jobs->active() && id!=CMD_AUTO_SERVER_STOP){
        setNotice(a,L"任务进行中，请先在自动化页取消测试或停止发射");return;
    }
    switch (id) {
    case CMD_NDI_DOWNLOAD:
    case CMD_NDI_BACKUP:
    case CMD_NPCAP_DOWNLOAD:
    case CMD_NPCAP_BACKUP: {
        const wchar_t* url = id == CMD_NDI_DOWNLOAD ? L"https://share.feijipan.com/s/cjgb2ivG" :
                             id == CMD_NDI_BACKUP ? L"https://yezi-jinn.lanzoub.com/ir7ZV4j39fvc" :
                             id == CMD_NPCAP_DOWNLOAD ? L"https://share.feijipan.com/s/fmg0nEes" :
                             L"https://yezi-jinn.lanzoub.com/ivxr54ip9iwh";
        auto result = reinterpret_cast<INT_PTR>(ShellExecuteW(a.hwnd, L"open", url, nullptr, nullptr, SW_SHOWNORMAL));
        if (result <= 32) showError(a, {L"无法打开下载页面", L"Windows 无法启动默认浏览器。", L"请检查默认浏览器设置后重试。", L"错误码=" + std::to_wstring(result), L"DOWNLOAD_OPEN_FAILED"});
        break;
    }
    case CMD_AUTHOR: {
        auto result = reinterpret_cast<INT_PTR>(ShellExecuteW(a.hwnd, L"open", L"https://github.com/yezijinn", nullptr, nullptr, SW_SHOWNORMAL));
        if (result <= 32) showError(a, {L"无法打开作者主页", L"Windows 无法启动默认浏览器。", L"请检查默认浏览器设置后重试。", L"错误码=" + std::to_wstring(result), L"AUTHOR_OPEN_FAILED"});
        break;
    }
    case CMD_HZBOX: {
        updateHzBox(a);
        if (a.hzboxProcess) {
            a.hzboxClosePending = true;
            updateHzBox(a);
            break;
        }
        wchar_t path[32768]{};
        if (!GetModuleFileNameW(nullptr, path, ARRAYSIZE(path))) {
            showError(a, makeWin32Error(L"获取程序路径", GetLastError(), L"请重新启动 LanStream。"));
            break;
        }
        std::wstring command = L"\"" + std::wstring(path) + L"\" --hzbox";
        STARTUPINFOW si{}; si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(path, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            showError(a, makeWin32Error(L"启动 HzBox", GetLastError(), L"请检查程序文件和系统资源后重试。"));
        } else {
            CloseHandle(pi.hThread);
            a.hzboxProcess = pi.hProcess;
            a.hzboxPid = pi.dwProcessId;
        }
        break;
    }
    case CMD_TAB_RUN:
        a.tab = a.screenshotOnly && a.engine.running() ? 3 : 0;
        break;
    case CMD_SHOT_TAB: a.tab = 3; break;
    case CMD_SHOT_OPEN_DIR: {
        const auto folder = screenshot::directoryPath(guiConfigPath(), wideToUtf8(a.text[F_SHOT_DIR]));
        std::error_code error;
        std::filesystem::create_directories(folder, error);
        if (error) {
            showError(a, makeWin32Error(L"创建截图目录", static_cast<DWORD>(error.value()),
                                        L"检查保存目录是否有效，并确认有写入权限。"));
            break;
        }
        const auto result = reinterpret_cast<INT_PTR>(
            ShellExecuteW(a.hwnd, L"open", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
        if (result <= 32)
            showError(a, {L"无法打开截图目录", L"Windows 未能打开文件夹。",
                          L"核对目录及访问权限后重试。", folder.wstring(), L"SHOT_OPEN_DIRECTORY"});
        break;
    }
    case CMD_SHOT_SENDER: if (!a.engine.running()) a.shotSender = !a.shotSender; break;
    case CMD_SHOT_RECEIVER: if (!a.engine.running()) a.shotReceiver = !a.shotReceiver; break;
    case CMD_SHOT_INPUT: if (!a.engine.running()) a.shotInput = !a.shotInput; break;
    case CMD_SHOT_SAVE:
    case CMD_SHOT_START: {
        if (a.engine.running()) {
            if (id == CMD_SHOT_START && a.screenshotOnly) stopEngine(a);
            break;
        }
        AppError err;
        if (!saveScreenshotSettings(a, err)) { showError(a, err); break; }
        if (id == CMD_SHOT_SAVE) { setNotice(a, L"已保存截图设置"); break; }
        if (!a.engine.start(L"screenshot", guiConfigPath(), err)) { showError(a, err); break; }
        a.screenshotOnly = true;
        a.engineStarted = true;
        a.engineExitHandled = false;
        a.exitCodeKnown = false;
        break;
    }
    case CMD_TAB_DIAG: a.tab = 1; refreshSelectedDiagnostics(a); break;
    case CMD_TAB_SET: a.tab = 2; break;
    case CMD_TAB_AUTO: a.tab = 4; break;
    case CMD_DXJP_DESKTOP:
    case CMD_DXJP_FINE:
    case CMD_DXJP_WGC: {
        if (!a.cfg.isSender() || a.ndiReceivePanel || a.phoneMode!=PhoneMode::Dxjp ||
            a.engine.running() || (a.jobs && a.jobs->active()) || customCapture(a.ini)) break;
        const bool wgc = id == CMD_DXJP_WGC;
        const bool fine = id == CMD_DXJP_FINE;
        auto updated = a.ini;
        updated.set("Sender","dxjp_screen_wgc", wgc ? "1" : "0");
        updated.set("Sender","dxgi_fine_timer", fine ? "1" : "0");
        AppError err;
        if (!updated.save(err)) { showError(a,err); break; }
        a.ini = std::move(updated);
        setNotice(a, wgc ? L"已选 WGC。采集屏幕中心，系统可能显示边框。" : fine ? L"已选 DXGI 高刷。停发时释放计时请求。" : L"已选 DXGI 常规。采集屏幕中心。");
        break;
    }
    case CMD_JPEG_RESTART:
    case CMD_DXJP_SIZE:
    case CMD_JPEG_DETAIL:
    case CMD_GPU_BOOST:
    case CMD_GPU_FLUSH: {
        if(a.engine.running() || (a.jobs && a.jobs->active()))break;
        auto updated=a.ini;
        const char* option=id==CMD_JPEG_RESTART?"jpeg_restart":
                           id==CMD_JPEG_DETAIL?"jpeg_detail":
                           id==CMD_GPU_BOOST?"gpu_boost":"gpu_flush";
        if(id==CMD_DXJP_SIZE)
            updated.set("Sender","dxjp_payload",a.ini.get("Sender","dxjp_payload","1200")=="1400"?"1200":"1400");
        else updated.set("Sender",option,a.ini.get("Sender",option,"0")=="1"?"0":"1");
        AppError err;
        if(updated.save(err))a.ini=std::move(updated);
        else showError(a,err);
        break;
    }
    case CMD_MATRIX: {
        if(a.engine.running() || !a.jobs)break;
        if(a.text[F_AUTO_IMAGE].empty())browseTargetImage(a);
        if(a.text[F_AUTO_IMAGE].empty())break;
        AppError err;
        if(!saveAutomationSettings(a,err)){showError(a,err);break;}
        try{
            auto job=a.jobs->matrixFromGui();
            if(job.contains("error"))setNotice(a,utf8ToWide(job.at("error").asString()));
            else setNotice(a,L"正在逐个测试手机模型，可取消批测。");
        }catch(const std::exception& e){setNotice(a,utf8ToWide(e.what()));}
        break;
    }
    case CMD_AUTO_SAVE: {
        AppError err;
        if (!saveAutomationSettings(a, err, true)) showError(a, err);
        else setNotice(a, L"自动化设置已保存");
        break;
    }
    case CMD_AUTO_CONNECT: {
        AppError err;
        int port = 0;
        if (!isValidIpv4(wideToUtf8(a.text[F_AUTO_HOST]))) {
            err.what = L"请填写手机的本机 IPv4";
            err.why = L"需要四段数字组成的地址。";
            err.next = L"在手机「推理」页选择与电脑同一网络的地址。只填一个地址，不要带端口。";
            showError(a, err); break;
        }
        if (!automationPort(a, F_AUTO_PORT, port, err) || !saveAutomationSettings(a, err)) {
            showError(a, err); break;
        }
        std::string error;
        if (!a.automation.connectPhone(wideToUtf8(a.text[F_AUTO_HOST]), port,
                                       wideToUtf8(a.text[F_AUTO_TOKEN]), &error)) {
            AppError e;
            e.what = L"手机 MCP 连接失败";
            e.why = utf8ToWide(error);
            e.next = L"在手机「鼠标 → 模型与配置 → MCP 网关」核对端口和令牌。保持手机前台，确认网络互通。";
            showError(a, e);
        } else {
            setNotice(a, L"手机已连接");
        }
        break;
    }
    case CMD_AUTO_DISCONNECT: a.automation.disconnectPhone(); break;
    case CMD_AUTO_SERVER_START: {
        AppError err;
        int port = 0;
        if (!automationPort(a, F_AUTO_SRV_PORT, port, err) || !saveAutomationSettings(a, err)) {
            showError(a, err); break;
        }
        std::string error;
        if (!a.automation.startServer(port, wideToUtf8(a.text[F_AUTO_SRV_TOKEN]), &error)) {
            AppError e;
            e.what = L"桌面 MCP 服务启动失败";
            e.why = utf8ToWide(error);
            e.next = L"换一个端口，或检查防火墙是否拦截。";
            showError(a, e);
        } else {
            setNotice(a, L"MCP 服务已启动");
        }
        break;
    }
    case CMD_AUTO_SERVER_STOP: a.automation.stopServer(); break;
    case CMD_AUTO_BROWSE: browseTargetImage(a); break;
    case CMD_AUTO_TARGET_OPEN: {
        AppError err;
        if (!saveAutomationSettings(a, err)) { showError(a, err); break; }
        std::string error;
        if (!a.automation.openTarget(a.text[F_AUTO_IMAGE], &error)) {
            AppError e;
            e.what = L"测试图片打开失败";
            e.why = utf8ToWide(error);
            e.next = L"选择一张 png/jpg/bmp 图片后重试。";
            showError(a, e);
        }
        break;
    }
    case CMD_AUTO_TARGET_CLOSE: a.automation.closeTarget(); break;
    case CMD_AUTO_MOTION_STATIC: a.automation.setMotion("static", 0, 1); break;
    case CMD_AUTO_MOTION_JUMP: a.automation.setMotion("jump", 120, 0.8); break;
    case CMD_AUTO_MOTION_DRIFT: a.automation.setMotion("mixed", 44, 1./6.4); break;
    case CMD_AUTO_MOTION_RUN: a.automation.setMotion("run", 120, 0.8); break;
    case CMD_AUTO_MOTION_FLY: a.automation.setMotion("fly", 140, 0.7); break;
    case CMD_AUTO_CALIBRATE: {
        std::string error;
        if (!a.automation.startCalibration(&error)) {
            AppError e;
            e.what = L"不能开始校准";
            e.why = utf8ToWide(error);
            e.next = L"先连接手机并确认鼠标盒子已连接。";
            showError(a, e);
        }
        break;
    }
    case CMD_AUTO_TUNE_START: {
        std::string error;
        if (!a.automation.startTuning("mixed", 6400, &error)) {
            AppError e;
            e.what = L"不能开始调参";
            e.why = utf8ToWide(error);
            e.next = L"先连接手机，再点「打开测试图」。";
            showError(a, e);
        }
        break;
    }
    case CMD_AUTO_TUNE_STOP: a.automation.requestTuneStop();setNotice(a,L"正在停止，请等待手机退出试调"); break;
    case CMD_KM: {
        std::string error;
        a.automation.mouseConnect("kmbox","",0,"",&error);
        if(!error.empty()) a.automation.log(utf8ToWide(error));
        break;
    }
    case CMD_ADAPTIVE: case CMD_RATE_PLAN: case CMD_ASSESS: case CMD_BENCH: case CMD_RELEASE_CHECK: case CMD_RATE: case CMD_MODES: case CMD_KM_TUNE: {
        if(a.engine.running() || a.automation.calibrating() || a.automation.tuning() ||
           a.automation.targetVisible() || !a.jobs){
            setNotice(a,L"请先停止发射，关闭测试图和其他测试");break;
        }
        AppError err;
        if(a.text[F_AUTO_IMAGE].empty()) browseTargetImage(a);
        if(a.text[F_AUTO_IMAGE].empty()) break;
        if(!saveAutomationSettings(a,err)){showError(a,err);break;}
        try{
            auto job=a.jobs->testFromGui(id==CMD_ADAPTIVE?"adaptive":id==CMD_RATE_PLAN?"rateplan":id==CMD_ASSESS?"assess":id==CMD_MODES?"modes":id==CMD_KM_TUNE?"tune":id==CMD_RATE?"throughput":id==CMD_BENCH?"loop":"release");
            if(job.contains("error"))setNotice(a,utf8ToWide(job.at("error").asString()));
            else setNotice(a,L"已开始测试，按 F1 或点取消测试可中止");
        }catch(const std::exception& e){setNotice(a,utf8ToWide(e.what()));}
        break;
    }
    case CMD_AUTO_MOUSE_SCAN: {
        std::string error;
        a.automation.mouseStatus(&error);
        if (!error.empty()) a.automation.log(L"[box] " + utf8ToWide(error));
        break;
    }
    case CMD_AUTO_MOUSE_CONNECT: {
        std::string error;
        a.automation.mouseConnect("makcu", "", 0, "", &error);
        if (!error.empty()) a.automation.log(L"[box] " + utf8ToWide(error));
        break;
    }
    case CMD_AUTO_MOUSE_DISCONNECT: {
        std::string error;
        a.automation.mouseDisconnect(&error);
        if (!error.empty()) a.automation.log(L"[box] " + utf8ToWide(error));
        break;
    }
    case CMD_AUTO_MOUSE_TEST: {
        std::string error;
        a.automation.mouseTestMove(&error);
        if (!error.empty()) a.automation.log(L"[box] " + utf8ToWide(error));
        break;
    }
    case CMD_CLOSE_ERROR: a.errorModal = false; a.lastError.clear(); break;
    case CMD_CLOSE_INFO:
        a.infoModal = false; a.infoTitle.clear(); a.infoBody.clear();
        if (a.updateState != App::UpdateState::Checking) a.updateState = App::UpdateState::Idle;
        break;
    case CMD_CHECK_UPDATE:
        if (!a.silentUpdate && a.updateState == App::UpdateState::Checking) break;
        a.startupChecked = true;
        a.silentUpdate = false;
        a.updateHighlightUntil = GetTickCount64() + 3000;
        if (a.updateState != App::UpdateState::Checking) {
            a.updateState = App::UpdateState::Checking;

            a.updateFuture = std::async(std::launch::async, checkUpdates);
        }
        break;
    case CMD_UPDATE_OPEN: {
        std::wstring url = a.updateResult.gitee
            ? L"https://gitee.com/yezijinn/lanstream/releases/tag/" + std::to_wstring(a.updateResult.latest)
            : L"https://github.com/yezijinn/lanstream/releases";
        auto result = reinterpret_cast<INT_PTR>(ShellExecuteW(a.hwnd, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL));
        if (result <= 32) showError(a, {L"无法打开更新页面", L"Windows 无法启动默认浏览器。", L"请检查默认浏览器设置后重试。", L"错误码=" + std::to_wstring(result), L"UPDATE_OPEN_FAILED"});
        else { a.infoModal = false; a.updateState = App::UpdateState::Idle; }
        break;
    }
    case CMD_TUTORIAL: a.tutorialTopic = 0; break;
    case CMD_TUTORIAL_CLOSE: a.tutorialTopic = -1; break;
    case CMD_YUNMENG_METHOD:
    case CMD_YUNMENG_METHOD + 1:
    case CMD_YUNMENG_METHOD + 2:
        a.yunmengMethod = id - CMD_YUNMENG_METHOD;
        break;
    case CMD_NDI_TUTORIAL_METHOD:
    case CMD_NDI_TUTORIAL_METHOD + 1:
    case CMD_NDI_TUTORIAL_METHOD + 2:
        a.ndiTutorialMethod = id - CMD_NDI_TUTORIAL_METHOD;
        break;
    case CMD_COPY_ERROR: {
        AppError e;
        if (!copyToClipboard(a.lastError.text(), &e)) guiLog(L"复制错误详情失败 " + e.text());
        break;
    }
    case CMD_PHONE_DXJP:
    case CMD_PHONE_OBS:
        if (a.engine.running()) break;
        if (a.phoneMode == PhoneMode::Standard && a.cfg.senderProtocol != "udp")
            a.text[F_SENDER_PORT] = L"12345";
        a.phoneMode = id == CMD_PHONE_DXJP ? PhoneMode::Dxjp : PhoneMode::Obs;
        break;
    case CMD_PHONE_STANDARD:
        if (!a.engine.running()) a.phoneMode = PhoneMode::Standard;
        break;
    case CMD_NDI:
        if (!a.engine.running()) a.phoneMode = PhoneMode::Ndi;
        break;
    case CMD_START: if (a.engine.running()) stopEngine(a); else startEngine(a); break;
    case CMD_NDI_RECEIVE:
        a.ndiReceivePanel = true;
        if (a.ndiSource.empty()) a.ndiSearchStatus = L"请先搜索 NDI 源";
        if (a.text[F_FWD_IP].empty()) {
            a.text[F_FWD_IP] = L"127.0.0.1";
            a.text[F_FWD_PORT] = L"12345";
        }
        break;
    case CMD_NDI_PREVIEW: a.ndiReceivePanel = false; break;
    case CMD_NDI_OBS: a.ndiObs = true; break;
    case CMD_NDI_LSTR: a.ndiObs = false; break;
    case CMD_NDI_PREV:
    case CMD_NDI_NEXT:
        if (!a.ndiSources.empty()) {
            auto it = std::find(a.ndiSources.begin(), a.ndiSources.end(), a.ndiSource);
            const size_t size = a.ndiSources.size();
            const size_t index = it == a.ndiSources.end() ? 0 :
                (static_cast<size_t>(it - a.ndiSources.begin()) + (id == CMD_NDI_NEXT ? 1 : size - 1)) % size;
            a.ndiSource = a.ndiSources[index];
        }
        break;
    case CMD_NDI_SEARCH:
        if (!a.ndiSearch.valid()) {
            a.ndiSearch = std::async(std::launch::async, [] {
                NdiReceive ndi;
                if (!ndi.open()) return std::make_pair(ndi.error(), std::vector<std::string>{});
                return std::make_pair(std::string{}, ndi.discover(1800));
            });
        }
        break;
    case CMD_CLEAR_LOG:
        if (a.engine.running()) {
            AppError err;
            err.what = L"引擎正在运行，不能清空日志";
            err.why = L"引擎仍在向当前日志文件写入，清空会让文件出现空洞或丢失正在写入的内容。";
            err.next = L"先回到“运行”页点“停止”，等引擎退出后再点“清空”。";
            err.detail = L"当前日志：" + a.engine.logPath();
            err.code = L"LOG_ENGINE_RUNNING";
            showError(a, err);
            break;
        }
        a.engine.clearLog();
        setNotice(a, L"日志已清空");
        break;
    case CMD_COPY_LOG: {
        a.engine.refreshLog();
        std::wstring all;
        for (const std::wstring& ln : a.engine.logLines()) {
            all += ln;
            all += L"\r\n";
        }
        if (all.empty()) {
            AppError e;
            e.what = L"没有可复制的日志内容";
            e.why = L"引擎尚未启动，或日志文件为空。日志路径：" + a.engine.logPath();
            e.next = L"点击“开始”启动引擎；或到日志目录打开历史日志后手动复制。";
            e.detail = L"日志行数=0";
            e.code = L"LOG_EMPTY";
            showError(a, e);
            break;
        }
        AppError e;
        if (!copyToClipboard(all, &e)) {
            showError(a, e);
        } else {
            guiLog(L"复制日志 " + std::to_wstring(a.engine.logLines().size()) + L" 行");
            setNotice(a, L"已复制日志 " + std::to_wstring(a.engine.logLines().size()) + L" 行");
        }
        break;
    }
    case CMD_OPEN_LOGFILE: {
        std::wstring p = a.engine.logPath();
        if (p.empty() || ::GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES) {
            AppError e;
            e.what = L"没有可打开的日志文件";
            e.why = L"引擎尚未产生日志文件；路径=" + (p.empty() ? L"（空）" : p);
            e.next = L"先点击“开始”启动引擎，再点“完整日志”。";
            e.detail = L"启动后日志写入 bin\\logs\\<角色>-时间.log";
            e.code = L"LOGFILE_MISSING";
            showError(a, e);
            break;
        }
        HINSTANCE r = ::ShellExecuteW(nullptr, L"open", p.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        INT_PTR rc = reinterpret_cast<INT_PTR>(r);
        if (rc <= 32) {
            AppError e;
            e.what = L"打开完整日志失败";
            std::wstring reason;
            switch (rc) {
            case 2: reason = L"找不到文件"; break;
            case 3: reason = L"找不到路径"; break;
            case 5: reason = L"拒绝访问"; break;
            case 8: reason = L"内存不足"; break;
            case 26: reason = L"无法共享打开"; break;
            case 27: reason = L"文件名不完整"; break;
            case 28: reason = L"操作超时"; break;
            case 29: reason = L"无法启动应用"; break;
            case 30: reason = L"无法打开关联程序"; break;
            case 31: reason = L"没有关联程序"; break;
            case 32: reason = L"找不到关联程序（DLL）"; break;
            default: reason = L"系统未返回更具体的原因"; break;
            }
            e.why = L"ShellExecuteW 返回 " + std::to_wstring(rc) + L"（" + reason + L"）";
            e.next = L"到日志目录手动打开：" + p;
            e.detail = L"目标=" + p;
            e.code = L"SHELL_EXEC_" + std::to_wstring(rc);
            showError(a, e);
        }
        break;
    }
    case CMD_REFRESH_LOG: a.engine.refreshLog(); InvalidateRect(a.hwnd, nullptr, FALSE); break;
    case CMD_OPEN_LOGDIR: {
        std::wstring dir = exeDir() + L"logs";
        AppError e;
        if (!openFolder(dir, &e)) showError(a, e);
        break;
    }
    case CMD_OPEN_CFGDIR: {
        std::wstring cfg = guiConfigPath();
        size_t slash = cfg.find_last_of(L"\\/");
        std::wstring dir = slash == std::wstring::npos ? exeDir() : cfg.substr(0, slash);
        AppError e;
        if (!openFolder(dir, &e)) showError(a, e);
        break;
    }
    case CMD_REFRESH_DIAG: refreshSelectedDiagnostics(a); break;
    case CMD_COPY_DIAG: {
        if (!a.diags.empty()) {
            size_t i = static_cast<size_t>(std::min(a.selectedDiag, static_cast<int>(a.diags.size()) - 1));
            const DiagResult& d = a.diags[i];
            std::wstring txt = L"检查项：" + d.name + L"\n" +
                L"状态：" + diagStatus(d.status) + L"\n检查什么：" + d.purpose +
                L"\n检查结果：" + d.why + L"\n如何处理：" + d.next + L"\n技术详情：" + d.detail;
            AppError e;
            if (!copyToClipboard(txt, &e)) showError(a, e);
        }
        break;
    }
    case CMD_SAVE: {
        AppError err;
        if (a.engine.running()) {
            err.what = L"引擎正在运行，不能保存设置";
            err.why = L"保存会改变角色/协议/端口，但当前引擎不会自动重启，界面与实际会不一致。";
            err.next = L"先到“运行”页点“停止”，再回设置页保存。";
            err.detail = L"本次设置未写入：" + guiConfigPath();
            err.code = L"CFG_ENGINE_RUNNING";
            showError(a, err); break;
        }
        ConfigData out;
        if (!collectSettings(a, out, err)) { showError(a, err); break; }
        // 设置页点击“保存”即保存；不弹系统确认框，避免浅色对话框破坏暗色主题。
        out.writeTo(a.ini);
        if (!a.ini.save(err)) { showError(a, err); break; }
        a.cfg.readFrom(a.ini);
        a.preview.reset();  // 角色/协议可能已变，旧预览映射与位图不再对应当前配置
        syncTextFromConfig(a);
        refreshDiagnostics(a.diags, a.cfg, a.ini);
        setNotice(a, L"设置已保存");
        break;
    }
    case CMD_WIZARD: {
        a.newInstall = !a.ini.exists();
        if (a.engine.running()) {
            AppError err;
            err.what = L"引擎正在运行，不能重新配置";
            err.why = L"向导会改变角色/协议/端口，但当前引擎不会自动重启。";
            err.next = L"先到“运行”页点“停止”，再运行向导。";
            err.detail = L"当前配置：" + guiConfigPath();
            err.code = L"CFG_ENGINE_RUNNING";
            showError(a, err); break;
        }
        a.wizardActive = true; a.wizardStep = 1;
        a.text[W_ROLE] = a.cfg.isSender() ? L"sender" : L"receiver";
        a.text[W_PROTOCOL] = utf8ToWide(a.cfg.activeProtocol());
        a.text[W_ADAPTER] = utf8ToWide(a.cfg.adapterGuid);
        a.text[W_PEER_IP] = utf8ToWide(a.cfg.targetIp);
        a.text[W_PEER_MAC] = utf8ToWide(a.cfg.targetMac);
        a.text[W_LISTEN] = std::to_wstring(a.cfg.listenPort);
        guiLog(std::wstring(L"打开向导，初始角色=") +
               (a.text[W_ROLE] == L"receiver" ? L"receiver" : L"sender"));
        break;
    }
    case CMD_ABOUT:
        showInfo(a, L"关于 LanStream",
                 L"LanStream 桌面端 v" LANSTREAM_VERSION L"\n"
                 L"纯 C++17 / Win32 / Direct2D + DirectWrite。\n"
                 L"单 exe：运行页以 --engine 派生自身为隐藏引擎进程。\n"
                 L"引擎有 Job 守护，退出/崩溃自动清理。\n\n"
                 L"作者主页 https://github.com/yezijinn");
        break;
    case CMD_WIZ_BACK: if (a.wizardStep > 1) --a.wizardStep; break;
    case CMD_WIZ_PHONE: {
        if (!a.wizardActive || a.wizardStep != 1 || !wizardIsSender(a) || a.ini.exists()) break;
        // Fresh installs only. Do not start capture or assume a peer address.
        IniStore initial = a.ini;
        ConfigData cfg;
        cfg.role = "sender";
        cfg.senderProtocol = "udp";
        cfg.udpDxjp = true;
        cfg.crop = 320;
        cfg.quality = 88;
        cfg.fps = 60;
        cfg.port = 12345;
        cfg.forwardPort = 0;
        cfg.writeTo(initial);
        AppError err;
        if (!initial.save(err)) { showError(a, err); break; }
        a.newInstall = false;
        a.ini = std::move(initial);
        a.cfg.readFrom(a.ini);
        a.wizardActive = false;
        a.wizardStep = 0;
        a.tab = 0;
        syncTextFromConfig(a);
        setNotice(a, L"请填写手机接收页的本机 IPv4 和端口，核对模型边长后再点「开始」。");
        break;
    }
    case CMD_WIZ_CANCEL: {
        // 取消不改已保存角色：仅恢复向导输入，不动 a.cfg / 配置文件。
        a.wizardActive = false;
        a.wizardStep = 0;
        syncTextFromConfig(a);
        guiLog(L"向导已取消（角色未写入，配置保持不变）");
        break;
    }
    case CMD_WIZ_NEXT: wizardNext(a); break;
    case CMD_WIZ_SAVE: wizardApply(a); break;
    // 角色只记为待定值，保存前 a.cfg.role 与配置文件保持不变。
    case CMD_ROLE_SENDER: a.text[W_ROLE] = L"sender"; break;
    case CMD_ROLE_RECEIVER: a.text[W_ROLE] = L"receiver"; break;
    case CMD_PROTO_ETHER:
    case CMD_PROTO_UDP:
        a.text[W_PROTOCOL] = (id == CMD_PROTO_ETHER ? L"ether" : L"udp");
        a.text[W_ADAPTER].clear();
        updateWizardAdapters(a);
        break;
    default:
        if (id >= CMD_TUTORIAL_TOPIC &&
            id < CMD_TUTORIAL_TOPIC + static_cast<int>(ARRAYSIZE(kTutorial))) {
            a.tutorialTopic = id - CMD_TUTORIAL_TOPIC;
        } else if (id >= CMD_WIZ_ADAPTER && id < CMD_WIZ_ADAPTER + 100) {
            const auto& adapters = a.wizardAdapters;
            int i = id - CMD_WIZ_ADAPTER;
            if (i >= 0 && i < static_cast<int>(adapters.size())) a.text[W_ADAPTER] = adapters[i].guid;
        } else if (id >= CMD_DIAG_ITEM_BASE && id < CMD_DIAG_ITEM_BASE + 100) {
            a.selectedDiag = id - CMD_DIAG_ITEM_BASE;
        }
        break;
    }
    InvalidateRect(a.hwnd, nullptr, FALSE);
}

// ---------- 窗口过程 ----------
static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    App& a = App::instance();
    switch (msg) {
    case WM_CREATE: {
        a.hwnd = hwnd;
        D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, a.factory.ReleaseAndGetAddressOf());
        RECT rc{}; ::GetClientRect(hwnd, &rc);
        a.w = static_cast<int>(rc.right); a.h = static_cast<int>(rc.bottom);
        a.sx = a.w / 1280.0f; a.sy = a.h / 800.0f;
        D2D1_SIZE_U sz = D2D1::SizeU(static_cast<UINT32>(a.w), static_cast<UINT32>(a.h));
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE);
        a.factory->CreateHwndRenderTarget(props, D2D1::HwndRenderTargetProperties(hwnd, sz),
                                          a.rt.ReleaseAndGetAddressOf());
        if (a.rt) a.rt->SetDpi(96, 96);
        DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                            reinterpret_cast<IUnknown**>(a.dwrite.ReleaseAndGetAddressOf()));
        recreateFonts(a);
        a.rt->CreateSolidColorBrush(C_TEXT, a.brush.ReleaseAndGetAddressOf());

        AppError err;
        a.jobs=std::make_unique<automation::DesktopJobs>(a.automation);
        a.jobs->install(guiConfigPath());
        bool loaded = a.ini.load(guiConfigPath(), err);
        a.newInstall = !loaded && !a.ini.exists();
        if (loaded) a.cfg.readFrom(a.ini);
        if (!loaded && (hasConfigOverride() || a.ini.exists())) {
            showError(a, err);
        } else if (!loaded || a.cfg.role != "sender" && a.cfg.role != "receiver") {
            a.wizardActive = true; a.wizardStep = 1;
            a.text[W_ROLE] = L"sender";
            a.text[W_PROTOCOL] = L"udp";
        } else {
            syncTextFromConfig(a);
        }
        {
            int mcpPort = 0;
            std::string mcpError;
            if (!parseInt(wideToUtf8(a.text[F_AUTO_SRV_PORT]), 1, 65535, mcpPort))
                guiLog(L"电脑 MCP 端口无效，服务未启动。请在自动化页修正后点「启动服务」。");
            else if (!a.automation.startServer(mcpPort, wideToUtf8(a.text[F_AUTO_SRV_TOKEN]), &mcpError))
                guiLog(L"自动化 MCP 服务未启动：" + utf8ToWide(mcpError));
        }
        refreshDiagnostics(a.diags, a.cfg, a.ini);
        ::SetTimer(hwnd, 1, 33, nullptr);
        return 0;
    }
    case WM_DPICHANGED: {
        // 本程序所有坐标均为 1280x800 逻辑坐标，按窗口实际像素尺寸用 sx/sy 缩放，
        // 渲染目标固定 96 DPI。若此处把 RT DPI 改成系统 DPI，D2D 会再乘一次缩放，
        // 导致跨显示器时布局放大溢出。只按建议矩形调整窗口，缩放由 WM_SIZE 完成。
        RECT* suggested = reinterpret_cast<RECT*>(lp);
        if (suggested) {
            ::SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                           suggested->right - suggested->left, suggested->bottom - suggested->top,
                           SWP_NOZORDER | SWP_NOACTIVATE);
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        // 最小客户区 960×640 是 96 DPI 的逻辑尺寸；高 DPI 必须按实际 DPI 放大，
        // 否则 150% 下最小窗口只有 640×427 逻辑像素，布局会被压缩裁字。
        auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
        UINT dpi = ::GetDpiForWindow(hwnd);
        if (!dpi) dpi = 96;
        const int minW = ::MulDiv(960, static_cast<int>(dpi), 96);
        const int minH = ::MulDiv(640, static_cast<int>(dpi), 96);
        RECT rc{0, 0, minW, minH};
        if (!::AdjustWindowRectExForDpi(&rc, WS_OVERLAPPEDWINDOW, FALSE, 0, dpi))
            ::AdjustWindowRectEx(&rc, WS_OVERLAPPEDWINDOW, FALSE, 0);
        mmi->ptMinTrackSize.x = rc.right - rc.left;
        mmi->ptMinTrackSize.y = rc.bottom - rc.top;
        return 0;
    }
    case WM_SIZE: {
        if (wp == SIZE_MINIMIZED) return 0;
        a.w = LOWORD(lp); a.h = HIWORD(lp);
        a.sx = a.w / 1280.0f; a.sy = a.h / 800.0f;
        recreateFonts(a);
        if (a.rt) a.rt->Resize(D2D1::SizeU(static_cast<UINT32>(a.w), static_cast<UINT32>(a.h)));
        a.editLayoutDirty = a.focus >= 0;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_TIMER: {
        ++a.tickCount;
        if (!a.startupChecked && a.tickCount >= 45) {
            a.startupChecked = a.silentUpdate = true;
            a.updateState = App::UpdateState::Checking;
            a.updateFuture = std::async(std::launch::async, checkUpdates);
        }
        if (a.updateHighlightUntil && GetTickCount64() >= a.updateHighlightUntil) {
            a.updateHighlightUntil = 0;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        if (a.ndiSearch.valid() && a.ndiSearch.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            std::pair<std::string, std::vector<std::string>> result;
            try {
                result = a.ndiSearch.get();
            } catch (const std::exception& error) {
                result.first = std::string("NDI 搜索任务异常退出。下一步：重试搜索；仍失败请重启程序。") +
                    " 错误详情：" + error.what();
            }
            auto& [error, sources] = result;
            a.ndiSources = std::move(sources);
            if (std::find(a.ndiSources.begin(), a.ndiSources.end(), a.ndiSource) == a.ndiSources.end())
                a.ndiSource = a.ndiSources.empty() ? "" : a.ndiSources.front();
            a.ndiSearchStatus = L"未找到在线 NDI 源";
            if (!error.empty()) {
                const std::wstring details = utf8ToWide(error);
                const auto next = details.find(L"下一步：");
                AppError e;
                e.what = L"无法搜索 NDI 源";
                e.why = details.substr(0, next);
                if (next != std::wstring::npos) e.next = details.substr(next + 4);
                e.code = L"NDI_SEARCH_RUNTIME";
                showError(a, e);
            }
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        if (!a.infoModal && !a.errorModal && !a.wizardActive && a.tutorialTopic < 0 &&
            a.updateState == App::UpdateState::Checking && a.updateFuture.valid() &&
            a.updateFuture.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            try { a.updateResult = a.updateFuture.get(); }
            catch (...) { a.updateResult = {}; }
            const int local = buildDate();
            const std::wstring current = L"你目前的版本：" + std::to_wstring(local) + L"\n";
            if (!a.updateResult.latest) {
                a.updateState = App::UpdateState::NetworkError;
                if (!a.silentUpdate) showInfo(a, L"提示", current + L"在线最新版本：访问 gitee.com / github.com 失败");
            } else if (a.updateResult.latest > local) {
                a.updateState = App::UpdateState::Available;
                showInfo(a, L"发现新版本", current + L"在线最新版本：" + std::to_wstring(a.updateResult.latest));
            } else {
                a.updateState = App::UpdateState::UpToDate;
                if (!a.silentUpdate) showInfo(a, L"提示", current + L"在线最新版本：" + std::to_wstring(a.updateResult.latest) + L"\n已是最新版本 无需更新");
            }
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        bool hadHzBox = a.hzboxProcess != nullptr;
        updateHzBox(a);
        if (hadHzBox && !a.hzboxProcess) InvalidateRect(hwnd, nullptr, FALSE);
        bool redraw = !a.notice.empty() && ::GetTickCount64() >= a.noticeUntil;
        redraw |= a.updateState == App::UpdateState::Checking && a.tickCount % 9 == 0;
        if (redraw) a.notice.clear();
        redraw |= a.tickCount % 27 == 0 && a.tutorialTopic < 0 &&
                  !a.wizardActive && !a.errorModal && !a.infoModal;
        if (a.engine.running()) {
            if (a.tickCount % 6 == 0) {
                a.engine.refreshLog();
                redraw |= a.tab == 0 && !a.wizardActive;
            }
            redraw |= !a.cfg.isSender() && a.tab == 0 && !a.wizardActive &&
                      !a.errorModal && !a.infoModal;
        } else if (a.engineStarted && !a.engineExitHandled) {
            DWORD code = 0;
            if (a.engine.hasExited(&code)) {
                a.jobs->manual=false;
                a.engineStarted = false;
                a.engineExitHandled = true;
                a.lastExitCode = code;
                a.exitCodeKnown = true;
                // 自然退出后关闭残留进程/线程句柄与预览映射，避免泄漏/旧画面残留。
                a.engine.stop(a.lastError);
                a.preview.reset();
                a.engine.refreshLog();
                redraw = true;
                if (code != 0) {
                    AppError e;
                    e.what = L"引擎异常退出";
                    e.why = L"采集/接收进程已结束，退出码=" + std::to_wstring(code) + L"。";
                    e.next = L"查看下方日志最后几行定位原因；修复后重新点“开始”。";
                    e.detail = L"日志=" + a.engine.logPath();
                    const auto& ls = a.engine.logLines();
                    for (auto it = ls.rbegin(); it != ls.rend(); ++it) {
                        const auto next = it->find(L"下一步：");
                        if (it->rfind(L"[错误] ", 0) != 0 || next == std::wstring::npos) continue;
                        e.why = it->substr(5, next - 5);
                        e.next = it->substr(next + 4);
                        break;
                    }
                    e.code = L"ENGINE_EXIT_" + std::to_wstring(code);
                    showError(a, e);
                }
            }
        }
        if (redraw && !::IsIconic(hwnd)) InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_COMMAND:
        if (reinterpret_cast<HWND>(lp) == a.edit && HIWORD(wp) == EN_CHANGE && a.focus >= 0) {
            wchar_t value[1025]{};
            const int length = ::GetWindowTextW(a.edit, value, ARRAYSIZE(value));
            a.text[a.focus].assign(value, length);
        }
        break;
    case WM_CTLCOLOREDIT:
        if (reinterpret_cast<HWND>(lp) == a.edit) {
            HDC hdc = reinterpret_cast<HDC>(wp);
            ::SetTextColor(hdc, RGB(0xE8, 0xEE, 0xF6));
            ::SetBkColor(hdc, RGB(0x12, 0x1A, 0x24));
            return reinterpret_cast<LRESULT>(a.editBrush);
        }
        break;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        ::BeginPaint(hwnd, &ps);
        if (a.rt) render(a);
        ::EndPaint(hwnd, &ps);
        if (a.editLayoutDirty && a.focus >= 0) {
            a.editLayoutDirty = false;
            for (const auto& region : a.regions) {
                if (region.id != a.focus + 1000) continue;
                positionEdit(a, region.r);
                break;
            }
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        float x = static_cast<float>(LOWORD(lp)), y = static_cast<float>(HIWORD(lp));
        if (a.logDragging && a.logTrackW > 0 && a.logThumbW > 0 && a.logScrollMax > 0) {
            float half = a.logThumbW / 2;
            float cx = std::max(a.logTrackX + half,
                                std::min(x, a.logTrackX + a.logTrackW - half));
            a.logScroll = (cx - a.logTrackX - half) / (a.logTrackW - a.logThumbW) * a.logScrollMax;
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        int newHover = -1;
        for (auto it = a.regions.rbegin(); it != a.regions.rend(); ++it)
            if (it->enabled && inside(it->r, x, y)) { newHover = it->id; break; }
        if (newHover != a.hoverId) { a.hoverId = newHover; InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    }
    case WM_LBUTTONDOWN: {
        float x = static_cast<float>(LOWORD(lp)), y = static_cast<float>(HIWORD(lp));
        a.pressId = -1;
        for (auto it = a.regions.rbegin(); it != a.regions.rend(); ++it)
            if (it->enabled && inside(it->r, x, y)) { a.pressId = it->id; break; }
        if (a.pressId == CMD_LOG_SCROLL) a.logDragging = true;
        if (a.focus >= 0 && a.pressId != a.focus + 1000) finishEdit(a);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_LBUTTONUP: {
        float x = static_cast<float>(LOWORD(lp)), y = static_cast<float>(HIWORD(lp));
        const Region* clicked = nullptr;
        for (auto it = a.regions.rbegin(); it != a.regions.rend(); ++it)
            if (it->enabled && inside(it->r, x, y)) { clicked = &*it; break; }
        if (clicked && clicked->id == a.pressId && clicked->id != CMD_LOG_SCROLL) {
            if (clicked->kind == Kind::Input) {
                beginEdit(a, *clicked);
                InvalidateRect(hwnd, nullptr, FALSE);
            } else {
                handleCommand(a, clicked->id);
            }
        }
        if (a.logDragging) { a.logDragging = false; InvalidateRect(hwnd, nullptr, FALSE); }
        a.pressId = -1;
        return 0;
    }
    case WM_MOUSEWHEEL: return DefWindowProcW(hwnd, msg, wp, lp);
    case WM_COPYDATA: {
        // 单实例：第二实例把命令行配置路径传过来
        auto* cd = reinterpret_cast<COPYDATASTRUCT*>(lp);
        if (cd && cd->dwData == 1 && cd->lpData && cd->cbData >= sizeof(wchar_t) &&
            cd->cbData % sizeof(wchar_t) == 0) {
            const auto* chars = static_cast<const wchar_t*>(cd->lpData);
            const size_t length = cd->cbData / sizeof(wchar_t);
            if (chars[length - 1] == L'\0' && chars[0] != L'\0') {
                const std::wstring path(chars, length - 1);
                if (a.engine.running() || a.automation.serverRunning()) {
                    showError(a, {L"运行中无法切换配置", L"当前引擎正在使用已加载的配置。",
                        L"停止引擎和 MCP 后，再打开指定配置。", path, L"CONFIG_IN_USE"});
                } else {
                    AppError err;
                    IniStore other;
                    if (other.load(path, err)) {
                        finishEdit(a);
                        setConfigOverride(path);
                        a.ini = std::move(other);
                        a.cfg.readFrom(a.ini);
                        syncTextFromConfig(a);
                        a.wizardActive = false;
                        refreshDiagnostics(a.diags, a.cfg, a.ini);
                    } else {
                        showError(a, err);
                    }
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
        }
        // 从最小化恢复并置前；否则用户双击第二实例时看不到任何反馈。
        if (::IsIconic(hwnd)) ::ShowWindow(hwnd, SW_RESTORE);
        ::SetForegroundWindow(hwnd);
        return 1;
    }
    case WM_DESTROY:
        a.automation.stopServer();
        ::KillTimer(hwnd, 1);
        if (a.hzboxProcess) CloseHandle(a.hzboxProcess);
        if (a.edit) ::DestroyWindow(a.edit);
        if (a.editFont) ::DeleteObject(a.editFont);
        if (a.editBrush) ::DeleteObject(a.editBrush);
        a.engine.stop(a.lastError);
        a.preview.reset();  // 退出前释放 SHM 映射/位图，避免旧句柄残留
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------- 入口 ----------
int runHzBox(HINSTANCE instance);

// 引擎入口声明：单 exe 下由 wWinMain 按 --engine 分派（外部链接，实现见 sender/receiver.cpp）。
int runSender(int argc, char* argv[]);
int runReceiver(int argc, char* argv[]);
void setSenderConfigPath(const std::wstring& p);
void setReceiverConfigPath(const std::wstring& p);

// 由 Windows 拆分参数，配置路径内的空格与 --engine 字样保留原意。
extern "C" int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int nCmd) {
    (void)nCmd;
    std::wstring role, config;
    bool hasEngine = false, configSpecified = false;
    int count = 0;
    if (LPWSTR* args = ::CommandLineToArgvW(::GetCommandLineW(), &count)) {
        for (int i = 1; i < count; ++i) {
            const std::wstring_view arg(args[i]);
            if (arg == L"--hzbox") { LocalFree(args); return runHzBox(hInst); }
            // Only this launch and its child engines inherit the override.
            // The restart markers still enable parallel decoding on the phone.
            if (arg == L"--flip-aware") {
                if (!SetEnvironmentVariableW(L"LANSTREAM_FLIP_AWARE", L"1")) {
                    ::LocalFree(args);
                    return 2;
                }
                continue;
            }
            if (arg == L"--jpeg-handoff") {
                if (!SetEnvironmentVariableW(L"LANSTREAM_JPEG_HANDOFF", L"1")) {
                    ::LocalFree(args);
                    return 2;
                }
                continue;
            }
            if (arg == L"--capture-guard") {
                if (!SetEnvironmentVariableW(L"LANSTREAM_CAPTURE_GUARD", L"1")) {
                    ::LocalFree(args);
                    return 2;
                }
                continue;
            }
            if (arg == L"--auto-refresh-core") {
                if (!SetEnvironmentVariableW(L"LANSTREAM_AUTO_REFRESH_CORE", L"1")) {
                    ::LocalFree(args);
                    return 2;
                }
                continue;
            }
            if (arg == L"--jpeg-single-thread") {
                if (!SetEnvironmentVariableW(L"LANSTREAM_SERIAL_JPEG", L"1")) {
                    ::LocalFree(args);
                    std::fprintf(stderr, "Cannot set single-thread JPEG mode.\n");
                    return 2;
                }
                continue;
            }
            if (arg == L"--engine") {
                hasEngine = true;
                if (i + 1 < count && args[i + 1][0] != L'-') role = args[++i];
            } else if (arg == L"--config") {
                configSpecified = true;
                if (i + 1 < count && args[i + 1][0] != L'-') config = args[++i];
            }
        }
        ::LocalFree(args);
    }
    // 引擎分派早于任何 GUI 初始化，参数错误写入引擎日志。
    if (hasEngine) {
        if(!config.empty() && (role==L"assess" || role==L"capacity" || role==L"calibrate" || role==L"modes" || role==L"tune" || role==L"loop" || role==L"release" || role==L"throughput")){
            IniStore ini;AppError err;
            if(!ini.load(config,err)) return 2;
            try{return automation::benchmark(ini,wideToUtf8(role),[](const std::wstring& msg){guiLog(msg);});}
            catch(...){return 2;}
        }
        if (!config.empty() && role == L"screenshot") {
            SetConsoleOutputCP(CP_UTF8);
            std::setvbuf(stdout, nullptr, _IONBF, 0);
            return screenshot::runDesktop(config);
        }
        if (!config.empty() && role == L"sender") {
            setSenderConfigPath(config);
            return runSender(0, nullptr);
        }
        if (!config.empty() && role == L"receiver") {
            setReceiverConfigPath(config);
            return runReceiver(0, nullptr);
        }
        std::fprintf(stderr, "[错误] 引擎需要角色 sender 或 receiver，并指定有效的 --config 路径。\n");
        return 2;
    }
    if (configSpecified && config.empty()) {
        ::MessageBoxW(nullptr, L"--config 后缺少文件路径。\n请填写完整路径，路径含空格时用双引号括起来。",
                      L"LanStream · 无法读取配置", MB_OK | MB_ICONERROR);
        return 2;
    }
    if (!config.empty()) setConfigOverride(config);
    ::SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // 单实例
    HANDLE mutex = ::CreateMutexW(nullptr, TRUE, L"Local\\LanStreamGUI_SingleInstance");
    if (mutex && ::GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = ::FindWindowW(L"LanStreamGUI", L"LanStream");
        if (other) {
            if (::IsIconic(other)) ::ShowWindow(other, SW_RESTORE);
            ::SetForegroundWindow(other);
            COPYDATASTRUCT cd{};
            const std::wstring& cfg = config;
            cd.dwData = 1; cd.cbData = static_cast<DWORD>((cfg.size() + 1) * sizeof(wchar_t));
            cd.lpData = const_cast<wchar_t*>(cfg.c_str());
            ::SendMessageW(other, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&cd));
        }
        ::CloseHandle(mutex);
        return 0;
    }
    ::InitCommonControls();
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"LanStreamGUI";
    wc.hbrBackground = static_cast<HBRUSH>(::GetStockObject(BLACK_BRUSH));
    wc.hCursor = ::LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    wc.hIcon = static_cast<HICON>(::LoadImageW(hInst, MAKEINTRESOURCEW(1), IMAGE_ICON,
        GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR | LR_SHARED));
    wc.hIconSm = static_cast<HICON>(::LoadImageW(hInst, MAKEINTRESOURCEW(1), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR | LR_SHARED));
    // 启动失败必须写明原因与下一步，不能静默 exit(1)（五字段错误，见 AppError::text）。
    if (!::RegisterClassExW(&wc)) {
        DWORD code = ::GetLastError();
        wchar_t hbuf[16]{}; swprintf_s(hbuf, L"0x%08X", code);
        AppError e;
        e.what = L"注册窗口类失败";
        e.why = L"RegisterClassExW 返回 FALSE，Win32 错误 " + std::wstring(hbuf) +
                L"：" + win32Reason(code) + L"。";
        e.next = L"确认系统资源充足、没有其他同名窗口类冲突后重启程序。";
        e.detail = L"类名=LanStreamGUI；Win32 错误码=" + std::to_wstring(code);
        e.code = L"WND_REGISTER_" + std::wstring(hbuf);
        guiLog(L"错误 " + e.text());
        ::MessageBoxW(nullptr, e.text().c_str(), L"LanStream · 出错了", MB_OK | MB_ICONERROR);
        if (mutex) ::CloseHandle(mutex);
        return 1;
    }

    int w = 1280, h = 800;
    RECT rc{0, 0, w, h};
    ::AdjustWindowRectEx(&rc, WS_OVERLAPPEDWINDOW, FALSE, 0);
    HWND hwnd = ::CreateWindowExW(0, L"LanStreamGUI", L"LanStream", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, rc.right - rc.left, rc.bottom - rc.top,
        nullptr, nullptr, hInst, nullptr);
    if (!hwnd) {
        DWORD code = ::GetLastError();
        wchar_t hbuf[16]{}; swprintf_s(hbuf, L"0x%08X", code);
        AppError e;
        e.what = L"创建主窗口失败";
        e.why = L"CreateWindowExW 返回 NULL，Win32 错误 " + std::wstring(hbuf) +
                L"：" + win32Reason(code) + L"。";
        e.next = L"关闭其他 LanStream 实例，或重启程序后重试。";
        e.detail = L"窗口类=LanStreamGUI；Win32 错误码=" + std::to_wstring(code);
        e.code = L"WND_CREATE_" + std::wstring(hbuf);
        guiLog(L"错误 " + e.text());
        ::MessageBoxW(nullptr, e.text().c_str(), L"LanStream · 出错了", MB_OK | MB_ICONERROR);
        if (mutex) ::CloseHandle(mutex);
        return 1;
    }
    // 在窗口首次显示前设置暗色，避免 DWM 缓存浅色标题栏。
    {
        const BOOL dark = TRUE;
        ::DwmSetWindowAttribute(hwnd, 19, &dark, sizeof(dark));
        ::DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));
        ::SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                       SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }
    ::ShowWindow(hwnd, SW_SHOW);
    ::UpdateWindow(hwnd);

    MSG msg{};
    while (::GetMessageW(&msg, nullptr, 0, 0)) {
        ::TranslateMessage(&msg);
        ::DispatchMessageW(&msg);
    }
    if (mutex) ::CloseHandle(mutex);
    return static_cast<int>(msg.wParam);
}
