// GENERIC (Windows paths). Bookkeeping for the plugins' hot reload (docs/CONSOLE.md, "Hot reload"):
// plugins are loaded from copies in <shadow root>\<pid>-<generation>\ (the shadow root is %TEMP%\shvi), so the
// files in shvi\plugins\ can be rebuilt while the game runs. These are the pure rules: folder names, which old
// folders to sweep, and how a copy's path maps back to the original for GetModuleFileName.
//
// Follows ViceHook's hot reload (MIT, Copyright (c) 2026 Ethan Aldrich, see NOTICE), written again here.
#pragma once
#include <cstdint>
#include <cwctype>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace shvi::reload {

// L"1234-2"
inline std::wstring ShadowDirName(std::uint32_t pid, std::uint32_t generation) {
    return std::to_wstring(pid) + L"-" + std::to_wstring(generation);
}

// "<pid>-<generation>", both decimal, nothing else.
inline bool ParseShadowDirName(std::wstring_view name, std::uint32_t* pid, std::uint32_t* generation) {
    std::size_t dash = name.find(L'-');
    if (dash == std::wstring_view::npos || dash == 0 || dash + 1 >= name.size()) return false;
    auto number = [](std::wstring_view s, std::uint32_t* out) {
        if (s.empty() || s.size() > 10) return false;
        std::uint64_t v = 0;
        for (wchar_t c : s) {
            if (c < L'0' || c > L'9') return false;
            v = v * 10 + static_cast<std::uint64_t>(c - L'0');
        }
        if (v > 0xFFFFFFFFull) return false;
        *out = static_cast<std::uint32_t>(v);
        return true;
    };
    return number(name.substr(0, dash), pid) && number(name.substr(dash + 1), generation);
}

// At start, a folder under the shadow root is removed when it is one of ours by name and its process is gone, or
// it carries our own pid (left by an earlier process that had the same id: nothing of ours is loaded yet).
inline bool ShouldSweep(std::wstring_view dirName, std::uint32_t currentPid, const std::function<bool(std::uint32_t)>& alive) {
    std::uint32_t pid = 0, gen = 0;
    if (!ParseShadowDirName(dirName, &pid, &gen)) return false;
    return pid == currentPid || !alive(pid);
}

inline bool StartsWithPathNoCase(std::wstring_view s, std::wstring_view prefix) {
    if (s.size() < prefix.size()) return false;
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        wchar_t a = s[i] == L'/' ? L'\\' : s[i], b = prefix[i] == L'/' ? L'\\' : prefix[i];
        if (std::towlower(a) != std::towlower(b)) return false;
    }
    return true;
}

// <root>\<pid>-<gen>\<file> -> <pluginsDir>\<file>. Anything else (another folder, a deeper path, a name that is
// not ours) gives nullopt. root and pluginsDir have no trailing separator.
inline std::optional<std::wstring> MapShadowPath(std::wstring_view path, std::wstring_view root, std::wstring_view pluginsDir) {
    if (root.empty() || !StartsWithPathNoCase(path, root) || path.size() <= root.size() + 1) return std::nullopt;
    wchar_t sep = path[root.size()];
    if (sep != L'\\' && sep != L'/') return std::nullopt;
    std::wstring_view rest = path.substr(root.size() + 1);
    std::size_t slash = rest.find_first_of(L"\\/");
    if (slash == std::wstring_view::npos || slash + 1 >= rest.size()) return std::nullopt;
    std::uint32_t pid = 0, gen = 0;
    if (!ParseShadowDirName(rest.substr(0, slash), &pid, &gen)) return std::nullopt;
    std::wstring_view file = rest.substr(slash + 1);
    if (file.find_first_of(L"\\/") != std::wstring_view::npos) return std::nullopt;
    return std::wstring(pluginsDir) + L"\\" + std::wstring(file);
}

// GetModuleFileName's contract for a path it substitutes: the whole path and its length when it fits, else
// n - 1 characters, a terminator, n as the result and *truncated (the caller sets ERROR_INSUFFICIENT_BUFFER).
template <class Char>
std::uint32_t CopyModulePath(std::basic_string_view<Char> path, Char* buf, std::uint32_t n, bool* truncated) {
    *truncated = false;
    if (!buf || n == 0) {
        *truncated = true;
        return 0;
    }
    if (path.size() < n) {
        path.copy(buf, path.size());
        buf[path.size()] = Char(0);
        return static_cast<std::uint32_t>(path.size());
    }
    path.copy(buf, n - 1);
    buf[n - 1] = Char(0);
    *truncated = true;
    return n;
}

}  // namespace shvi::reload
