// ether_stream/common/ini_reader.h
// 用途： BOM 容错的 INI 读取（UTF-8 BOM / UTF-8 无 BOM / ASCII / GBK 配置值）。
// 背景： Windows 记事本另存 UTF-8 会写 EF BB BF；GetPrivateProfileString(A/W)
//       遇到 BOM 时把 "[Sender]" 当成 "[?Sender]"，protocol 读空后静默回退 ETHER。
// 契约： 键名/节名大小写不敏感；注释 ; # 忽略；首个同键值生效；
//       返回值为原始字节（配置值均为 ASCII，GBK 仅出现在注释中）。
// 不依赖 Npcap / C++20；不产生临时文件；不使用任何宏后门。
#pragma once

#ifndef ETHER_STREAM_INI_READER_H
#define ETHER_STREAM_INI_READER_H

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

class IniReader {
public:
    explicit IniReader(const std::string& path) { load(path); }

    bool loaded() const { return loaded_; }
    bool hasUtf8Bom() const { return utf8Bom_; }
    bool hasUtf16Bom() const { return utf16Bom_; }
    const std::string& error() const { return error_; }

    // 大小写不敏感查找；忽略首尾空白与行尾注释；未找到返回 def。
    std::string get(const char* section, const char* key, const char* def) const {
        std::string cur;
        bool inSection = false;
        for (const std::string& raw : lines_) {
            const char* p = raw.c_str();
            while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
            if (!*p || *p == ';' || *p == '#') continue;
            if (*p == '[') {
                const char* q = std::strchr(p, ']');
                if (!q) continue;
                std::string name(p + 1, q);
                trim(name);
                inSection = ieq(name, section);
                continue;
            }
            if (!inSection) continue;
            const char* eq = std::strchr(p, '=');
            if (!eq) continue;
            std::string k(p, eq);
            std::string v(eq + 1);
            trim(k);
            // 去掉行尾注释（; 或 #）
            for (size_t i = 0; i < v.size(); ++i) {
                if (v[i] == ';' || v[i] == '#') { v.resize(i); break; }
            }
            trim(v);
            if (ieq(k, key)) return v;  // 首个同键值生效，与 GetPrivateProfileString 一致
        }
        (void)cur;
        return def ? std::string(def) : std::string();
    }

private:
    static void trim(std::string& s) {
        size_t a = 0, b = s.size();
        while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
        while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' ||
                         s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
        s = (a == 0 && b == s.size()) ? s : s.substr(a, b - a);
    }
    static bool ieq(const std::string& a, const char* b) {
        if (!b) return false;
        size_t n = std::strlen(b);
        if (a.size() != n) return false;
        for (size_t i = 0; i < n; ++i) {
            unsigned char ca = static_cast<unsigned char>(a[i]);
            unsigned char cb = static_cast<unsigned char>(b[i]);
            if (ca >= 'A' && ca <= 'Z') ca = static_cast<unsigned char>(ca - 'A' + 'a');
            if (cb >= 'A' && cb <= 'Z') cb = static_cast<unsigned char>(cb - 'A' + 'a');
            if (ca != cb) return false;
        }
        return true;
    }
    // 路径既可能是 UTF-8（GUI/sender 传入），也可能是 GBK/ANSI（receiver 的 argv）。
    // 先按 UTF-8 转宽字符；不是合法 UTF-8 再回退当前 ANSI 代码页。
    static FILE* openBinary(const std::string& path) {
        if (path.empty()) return nullptr;
        int n = ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, path.c_str(), -1, nullptr, 0);
        UINT cp = CP_UTF8;
        if (n <= 0) {
            cp = CP_ACP;
            n = ::MultiByteToWideChar(cp, 0, path.c_str(), -1, nullptr, 0);
        }
        if (n <= 0) return nullptr;
        std::wstring w(static_cast<size_t>(n), L'\0');
        ::MultiByteToWideChar(cp, 0, path.c_str(), -1, &w[0], n);
        w.resize(static_cast<size_t>(n - 1));
        FILE* f = nullptr;
        if (::_wfopen_s(&f, w.c_str(), L"rb") != 0) return nullptr;
        return f;
    }

    void load(const std::string& path) {
        FILE* f = openBinary(path);
        if (!f) { error_ = "fopen failed: " + path; return; }
        std::vector<unsigned char> bytes;
        unsigned char tmp[4096];
        size_t n;
        while ((n = std::fread(tmp, 1, sizeof(tmp), f)) > 0) {
            bytes.insert(bytes.end(), tmp, tmp + n);
        }
        std::fclose(f);
        size_t pos = 0;
        if (bytes.size() >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF) {
            utf8Bom_ = true;
            pos = 3;
        } else if (bytes.size() >= 2 && ((bytes[0] == 0xFF && bytes[1] == 0xFE) ||
                                         (bytes[0] == 0xFE && bytes[1] == 0xFF))) {
            utf16Bom_ = true;
            error_ = "UTF-16 BOM 不被支持；请用配置向导另存为 ANSI/GBK 或 UTF-8 无 BOM";
            // 设为已加载，让调用方先进入 hasUtf16Bom() 专用分支，
            // 否则会被 !loaded() 的通用“无法读取”提示抢先，误导用户查权限/占用。
            loaded_ = true;
            return;
        }
        std::string rest(reinterpret_cast<const char*>(bytes.data() + pos), bytes.size() - pos);
        size_t start = 0;
        while (start <= rest.size()) {
            size_t e = rest.find('\n', start);
            if (e == std::string::npos) {
                lines_.push_back(rest.substr(start));
                break;
            }
            std::string line = rest.substr(start, e - start);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            lines_.push_back(line);
            start = e + 1;
        }
        loaded_ = true;
    }

    std::vector<std::string> lines_;
    bool loaded_ = false;
    bool utf8Bom_ = false;
    bool utf16Bom_ = false;
    std::string error_;
};

#endif // ETHER_STREAM_INI_READER_H
