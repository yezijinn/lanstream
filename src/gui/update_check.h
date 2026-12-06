#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#include <algorithm>
#include <cstring>
#include <cstdlib>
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
            DWORD available = 0;
            while (body.size() < 4 * 1024 * 1024 && WinHttpQueryDataAvailable(request, &available) && available) {
                std::string chunk(available, '\0');
                DWORD read = 0;
                if (!WinHttpReadData(request, chunk.data(), available, &read) || !read) break;
                chunk.resize(read);
                body += chunk;
            }
        }
    }
    if (request) WinHttpCloseHandle(request);
    if (connection) WinHttpCloseHandle(connection);
    WinHttpCloseHandle(session);
    return body;
}

inline int latestTag(const std::string& body, bool gitee) {
    const std::regex pattern(gitee ? R"rx("name"\s*:\s*"([0-9]{6,8})")rx" :
        R"rx(yezijinn/lanstream/(?:tree|releases/tag)/([0-9]{6,8})(?:["'<>?#/\s]|$))rx",
        std::regex::icase);
    int latest = 0;
    for (std::sregex_iterator it(body.begin(), body.end(), pattern), end; it != end; ++it)
        latest = std::max(latest, std::stoi((*it)[1].str()));
    return latest;
}

inline UpdateResult checkUpdates() {
    int latest = latestTag(fetchUpdatePage(L"gitee.com", L"/api/v5/repos/yezijinn/lanstream/tags"), true);
    if (latest) return {latest, true};
    latest = latestTag(fetchUpdatePage(L"github.com", L"/yezijinn/lanstream/tags"), false);
    return {latest, false};
}
