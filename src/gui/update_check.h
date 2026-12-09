#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#include <algorithm>
#include <cstring>
#include <cstdlib>
#include <iterator>
#include <string_view>
#include <regex>
#include <string>

struct UpdateResult { int latest = 0; bool gitee = false; };

inline int buildDate() {
    const char* date = __DATE__;
    const char* months = "JanFebMarAprMayJunJulAugSepOctNovDec";
    const char* month = std::strstr(months, std::string(date, 3).c_str());
    return std::atoi(date + 7) * 10000 + (month ? static_cast<int>((month - months) / 3 + 1) : 0) * 100 +
           std::atoi(date + 4);
}

inline std::string fetchUpdatePage(const wchar_t* host, const wchar_t* path) {
    std::string body;
    HINTERNET session = WinHttpOpen(L"LanStream-update-check", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) return body;
    WinHttpSetTimeouts(session, 10000, 10000, 10000, 10000);
    HINTERNET connection = WinHttpConnect(session, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET request = connection ? WinHttpOpenRequest(connection, L"GET", path, nullptr,
                                      WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE) : nullptr;
    if (request && WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                                     WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(request, nullptr)) {
        DWORD status = 0, statusSize = sizeof(status);
        if (WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusSize, WINHTTP_NO_HEADER_INDEX) &&
            status == 200) {
            constexpr size_t maxBytes = 4 * 1024 * 1024;
            char chunk[16384];
            for (;;) {
                DWORD read = 0;
                if (!WinHttpReadData(request, chunk, sizeof(chunk), &read) ||
                    read > maxBytes - body.size()) {
                    body.clear();
                    break;
                }
                if (!read) break;
                body.append(chunk, read);
            }
        }
    }
    if (request) WinHttpCloseHandle(request);
    if (connection) WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
    return body;
}

inline int dateTag(std::string_view tag) {
    if (tag.size() != 8 || tag.find_first_not_of("0123456789") != tag.npos) return 0;
    int value = 0;
    for (char digit : tag) value = value * 10 + digit - '0';
    const int year = value / 10000;
    const int month = value / 100 % 100;
    const int day = value % 100;
    constexpr int days[]{31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (year < 1000 || month < 1 || month > 12 || day < 1) return 0;
    const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    return day <= days[month - 1] + (month == 2 && leap) ? value : 0;
}

inline int latestTag(const std::string& body, bool gitee) {
    static const std::regex html(
        R"rx(yezijinn/lanstream/(?:tree|releases/tag)/([0-9]{8})(?:["'<>?#/\s]|$))rx", std::regex::icase);
    static const std::regex json(R"rx("(?:[^"\\]|\\.)*"|[{}\[\]:,])rx");
    int latest = 0;
    if (!gitee) {
        for (std::sregex_iterator it(body.begin(), body.end(), html), end; it != end; ++it)
            latest = std::max(latest, dateTag((*it)[1].str()));
        return latest;
    }
    const auto first = body.find_first_not_of(" \r\n\t");
    const auto last = body.find_last_not_of(" \r\n\t");
    if (first == body.npos || body[first] != '[' || body[last] != ']') return 0;
    int depth = 0;
    char previous = 0;
    for (std::sregex_iterator it(body.begin(), body.end(), json), end; it != end; ++it) {
        const auto token = it->str();
        if (token == "[" || token == "{") ++depth;
        else if (token == "]" || token == "}") --depth;
        else if (depth == 2 && (previous == '{' || previous == ',') && token == "\"name\"") {
            auto value = std::next(it);
            if (value != end && value->str() == ":" && ++value != end) {
                const auto quoted = value->str();
                if (quoted.size() == 10 && quoted.front() == '"' && quoted.back() == '"')
                    latest = std::max(latest, dateTag(std::string_view(quoted).substr(1, 8)));
            }
        }
        previous = token.front();
    }
    return depth == 0 ? latest : 0;
}

inline UpdateResult checkUpdates() {
    int latest = latestTag(fetchUpdatePage(L"gitee.com", L"/api/v5/repos/yezijinn/lanstream/tags"), true);
    if (latest) return {latest, true};
    latest = latestTag(fetchUpdatePage(L"github.com", L"/yezijinn/lanstream/tags"), false);
    return {latest, false};
}
