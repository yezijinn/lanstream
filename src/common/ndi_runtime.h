#pragma once

#include <windows.h>
#include <string>

namespace ndi_runtime {

inline HMODULE load(DWORD& error) {
    constexpr wchar_t dll[] = L"Processing.NDI.Lib.x64.dll";
    constexpr wchar_t variable[] = L"NDI_RUNTIME_DIR_V6";
    error = ERROR_FILE_NOT_FOUND;
    auto tryDirectory = [&](const wchar_t* directory) -> HMODULE {
        // Load only absolute paths. The configured directory may contain Chinese characters.
        if (!directory[0] || !((directory[1] == L':' &&
            (directory[2] == L'\\' || directory[2] == L'/')) ||
            (directory[0] == L'\\' && directory[1] == L'\\'))) return nullptr;
        const auto path = std::wstring(directory) + L"\\" + dll;
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
            const DWORD code = GetLastError();
            if (code != ERROR_FILE_NOT_FOUND && code != ERROR_PATH_NOT_FOUND) error = code;
            return nullptr;
        }
        HMODULE module = LoadLibraryExW(path.c_str(), nullptr,
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!module) error = GetLastError();
        return module;
    };
    wchar_t directory[32768]{};
    const DWORD size = GetEnvironmentVariableW(variable, directory, ARRAYSIZE(directory));
    if (size && size < ARRAYSIZE(directory))
        if (auto module = tryDirectory(directory)) return module;

    // Explorer and already-open shells can still carry the pre-install environment.
    auto tryRegistered = [&](HKEY root, const wchar_t* key) -> HMODULE {
        DWORD bytes = sizeof(directory);
        if (RegGetValueW(root, key, variable, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ,
                         nullptr, directory, &bytes) != ERROR_SUCCESS) return nullptr;
        return tryDirectory(directory);
    };
    if (auto module = tryRegistered(HKEY_CURRENT_USER, L"Environment")) return module;
    if (auto module = tryRegistered(HKEY_LOCAL_MACHINE,
            L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Environment")) return module;

    const DWORD programFiles = GetEnvironmentVariableW(L"ProgramFiles", directory, ARRAYSIZE(directory));
    if (programFiles && programFiles < ARRAYSIZE(directory)) {
        const auto standard = std::wstring(directory) + L"\\NDI\\NDI 6 Runtime\\v6";
        if (auto module = tryDirectory(standard.c_str())) return module;
    }
    auto module = LoadLibraryExW(dll, nullptr, LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
    if (!module && GetLastError() != ERROR_MOD_NOT_FOUND) error = GetLastError();
    return module;
}

inline std::string failure(DWORD error) {
    if (error == ERROR_FILE_NOT_FOUND)
        return "找不到 NDI 6 x64 Runtime。下一步：从 https://ndi.link/NDIRedistV6 安装后重试。";
    return "无法加载 NDI 6 x64 Runtime（Windows 错误码 " + std::to_string(error) +
        "）。下一步：从 https://ndi.link/NDIRedistV6 重新安装官方 x64 Runtime 后重试。";
}

} // namespace ndi_runtime
