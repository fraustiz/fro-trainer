// FRO Trainer updates. Asks GitHub for the latest release of fraustiz/fro-trainer; on request downloads its
// trainer.asi and shvi_core.dll over HTTPS, checks each one against the SHA-256 GitHub lists for it, and puts
// them in place of the running files. Windows lets a loaded DLL be renamed but not overwritten, so the
// running file becomes "<name>.old-<n>" (removed at the next start) and the new one takes effect at the next
// game start. Windows only: on other platforms the trainer has no update row.
#pragma once

#include <atomic>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// trainer.hpp undefines near/far (game names); these headers still spell FAR as `far`
#pragma push_macro("far")
#pragma push_macro("near")
#undef far
#undef near
#define far
#define near
#include <bcrypt.h>
#include <winhttp.h>
#pragma pop_macro("near")
#pragma pop_macro("far")
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")
#endif

namespace fro {

inline constexpr const char* kVersion = "0.3.1";  // the release tag is "v" + this
inline constexpr const char* kLatestUrl = "https://api.github.com/repos/fraustiz/fro-trainer/releases/latest";
inline constexpr const char* kDownloadPrefix = "https://github.com/fraustiz/fro-trainer/releases/download/";

struct Version {
    int major = 0, minor = 0, patch = 0;
    bool ok = false;
};
inline Version ParseVersion(const std::string& text) {
    Version v;
    const char* s = text.c_str();
    if (*s == 'v' || *s == 'V') ++s;
    int n = std::sscanf(s, "%d.%d.%d", &v.major, &v.minor, &v.patch);
    v.ok = n >= 2;
    return v;
}
inline bool Newer(const Version& a, const Version& b) {  // a > b
    if (a.major != b.major) return a.major > b.major;
    if (a.minor != b.minor) return a.minor > b.minor;
    return a.patch > b.patch;
}

struct Asset {
    std::string name, url, sha256;  // sha256: lower-case hex, empty when GitHub gave none
};
struct Release {
    std::string tag;
    std::vector<Asset> assets;
    const Asset* Find(const std::string& name) const {
        for (const Asset& a : assets)
            if (a.name == name) return &a;
        return nullptr;
    }
};

// The string value of `"key": "..."` found at or after `from`, or empty. `at` gets the key's position.
inline std::string JsonString(const std::string& json, std::size_t from, const char* key, std::size_t* at = nullptr) {
    const std::string k = std::string("\"") + key + "\"";
    std::size_t p = json.find(k, from);
    if (at) *at = p;
    if (p == std::string::npos) return {};
    p = json.find_first_not_of(" \t\r\n", p + k.size());
    if (p == std::string::npos || json[p] != ':') return {};
    p = json.find_first_not_of(" \t\r\n", p + 1);
    if (p == std::string::npos || json[p] != '"') return {};
    std::string out;
    for (++p; p < json.size() && json[p] != '"'; ++p) {
        char c = json[p];
        if (c == '\\' && p + 1 < json.size()) {
            c = json[++p];
            if (c == 'n') c = '\n';
            else if (c == 't') c = '\t';
        }
        out += c;
    }
    return out;
}

// GitHub's "latest release" answer: the tag, and each asset whose download URL is in this repository's
// releases (its name is the URL's last part; its digest is the "digest" listed before the URL).
inline Release ParseRelease(const std::string& json) {
    Release r;
    r.tag = JsonString(json, 0, "tag_name");
    std::size_t assets = json.find("\"assets\"");
    if (assets == std::string::npos) return r;
    std::size_t from = assets, prevUrl = assets;
    for (;;) {
        std::size_t at = 0;
        std::string url = JsonString(json, from, "browser_download_url", &at);
        if (at == std::string::npos) break;
        from = at + 1;
        Asset a;
        a.url = url;
        a.name = url.substr(url.find_last_of('/') + 1);
        std::size_t dAt = 0;
        std::string digest = JsonString(json, prevUrl, "digest", &dAt);
        if (dAt != std::string::npos && dAt < at && digest.rfind("sha256:", 0) == 0) {
            a.sha256 = digest.substr(7);
            for (char& c : a.sha256) c = static_cast<char>(c >= 'A' && c <= 'F' ? c - 'A' + 'a' : c);
        }
        prevUrl = at;
        if (url.rfind(kDownloadPrefix, 0) == 0 && !a.name.empty()) r.assets.push_back(std::move(a));
    }
    return r;
}

// HTTPS GET into `body` (at most `maxBytes`). `status` gets the HTTP status (0 when the request failed).
using Fetch = std::function<bool(const std::string& url, std::string& body, int& status, std::string& err)>;
using Hash = std::function<std::string(const std::string& data)>;  // SHA-256, lower-case hex

#ifdef _WIN32
inline bool HttpsGet(const std::string& url, std::string& body, int& status, std::string& err) {
    constexpr std::size_t kMax = 64u << 20;
    status = 0;
    body.clear();
    if (url.rfind("https://", 0) != 0) {
        err = "not an https URL";
        return false;
    }
    const std::size_t slash = url.find('/', 8);
    const std::string host = url.substr(8, slash == std::string::npos ? std::string::npos : slash - 8);
    const std::string path = slash == std::string::npos ? "/" : url.substr(slash);
    auto wide = [](const std::string& s) { return std::wstring(s.begin(), s.end()); };  // URLs are ASCII
    HINTERNET session = WinHttpOpen(L"FRO-Trainer-Updater", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        err = "WinHttpOpen failed";
        return false;
    }
    WinHttpSetTimeouts(session, 10000, 10000, 15000, 60000);
    bool ok = false;
    HINTERNET connect = WinHttpConnect(session, wide(host).c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET req = connect ? WinHttpOpenRequest(connect, L"GET", wide(path).c_str(), nullptr, WINHTTP_NO_REFERER,
                                                 WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                            : nullptr;
    const wchar_t* headers = L"Accept: application/vnd.github+json, application/octet-stream\r\nX-GitHub-Api-Version: 2022-11-28\r\n";
    if (!req) {
        err = "cannot open the request";
    } else if (!WinHttpSendRequest(req, headers, static_cast<DWORD>(-1L), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
               !WinHttpReceiveResponse(req, nullptr)) {
        char b[48];
        std::snprintf(b, sizeof(b), "no answer (error %lu)", GetLastError());
        err = b;
    } else {
        DWORD code = 0, size = sizeof(code);
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &code,
                            &size, WINHTTP_NO_HEADER_INDEX);
        status = static_cast<int>(code);
        ok = true;
        for (DWORD avail = 0; ok && WinHttpQueryDataAvailable(req, &avail) && avail;) {
            const std::size_t old = body.size();
            if (old + avail > kMax) {
                err = "answer too large";
                ok = false;
                break;
            }
            body.resize(old + avail);
            DWORD got = 0;
            if (!WinHttpReadData(req, &body[old], avail, &got)) {
                err = "download interrupted";
                ok = false;
            }
            body.resize(old + got);
        }
        if (ok && status != 200) {
            char b[32];
            std::snprintf(b, sizeof(b), "HTTP %d", status);
            err = b;
            ok = false;
        }
    }
    if (req) WinHttpCloseHandle(req);
    if (connect) WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);
    return ok;
}

inline std::string Sha256Hex(const std::string& data) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    unsigned char digest[32] = {};
    std::string out;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return out;
    if (BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) == 0 &&
        BCryptHashData(h, reinterpret_cast<PUCHAR>(const_cast<char*>(data.data())), static_cast<ULONG>(data.size()), 0) == 0 &&
        BCryptFinishHash(h, digest, sizeof(digest), 0) == 0) {
        static const char kHex[] = "0123456789abcdef";
        for (unsigned char b : digest) {
            out += kHex[b >> 4];
            out += kHex[b & 15];
        }
    }
    if (h) BCryptDestroyHash(h);
    BCryptCloseAlgorithmProvider(alg, 0);
    return out;
}

inline bool ReadWhole(const std::string& path, std::string& out) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    out.clear();
    char buf[65536];
    for (std::size_t n; (n = std::fread(buf, 1, sizeof(buf), f)) > 0;) out.append(buf, n);
    std::fclose(f);
    return true;
}
inline bool WriteWhole(const std::string& path, const std::string& data) {
    std::FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    const bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
    return std::fclose(f) == 0 && ok;
}

class Updater {
public:
    enum class State { Idle, Checking, UpToDate, NoRelease, Available, Installing, Installed, Failed };
    struct Target {
        std::string asset;  // the release asset's name
        std::string path;   // the file it replaces
    };
    using Log = std::function<void(const std::string&)>;

    // `async` false runs checks and installs inline (tests).
    Updater(std::string current, std::vector<Target> targets, Log log, Fetch fetch = HttpsGet, Hash hash = Sha256Hex,
            bool async = true)
        : s_(std::make_shared<Shared>()) {
        s_->current = std::move(current);
        s_->targets = std::move(targets);
        s_->log = std::move(log);
        s_->fetch = std::move(fetch);
        s_->hash = std::move(hash);
        s_->async = async;
    }

    // Removes the "<name>.old-<n>" files a previous update left beside each target (no longer loaded).
    void CleanOld() const {
        for (const Target& t : s_->targets) {
            const std::size_t cut = t.path.find_last_of("\\/");
            const std::string dir = cut == std::string::npos ? std::string() : t.path.substr(0, cut + 1);
            WIN32_FIND_DATAA fd;
            HANDLE h = FindFirstFileA((t.path + ".old-*").c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) continue;
            do DeleteFileA((dir + fd.cFileName).c_str());
            while (FindNextFileA(h, &fd));
            FindClose(h);
        }
    }

    void Check() { Start(false); }
    void Install() {
        if (s_->state == State::Available) Start(true);
    }
    // The menu row's Enter: installs an available update, otherwise checks again.
    void Select() {
        if (s_->state == State::Available) Install();
        else if (s_->state != State::Checking && s_->state != State::Installing && s_->state != State::Installed) Check();
    }
    State GetState() const { return s_->state; }
    std::string Latest() const {
        std::lock_guard<std::mutex> lock(s_->m);
        return s_->release.tag;
    }
    // The menu row's badge.
    std::string Badge() const {
        switch (s_->state.load()) {
        case State::Idle: return "v" + s_->current;
        case State::Checking: return "CHECKING";
        case State::UpToDate:
        case State::NoRelease: return "v" + s_->current + "  UP TO DATE";
        case State::Available: return "NEW " + Latest();
        case State::Installing: return "INSTALLING";
        case State::Installed: return Latest() + "  RESTART THE GAME";
        case State::Failed: return "FAILED";
        }
        return {};
    }
    std::string Error() const {
        std::lock_guard<std::mutex> lock(s_->m);
        return s_->error;
    }

private:
    struct Shared {
        std::string current;
        std::vector<Target> targets;
        Log log;
        Fetch fetch;
        Hash hash;
        bool async = true;
        std::atomic<State> state{State::Idle};
        std::atomic<bool> busy{false};
        std::mutex m;
        Release release;
        std::string error;
    };

    void Start(bool install) {
        if (s_->busy.exchange(true)) return;
        s_->state = install ? State::Installing : State::Checking;
        auto s = s_;
        auto job = [s, install] {
            if (install) DoInstall(*s);
            else DoCheck(*s);
            s->busy = false;
        };
        if (!s_->async) job();
        else RunDetached(std::move(job));
    }
#ifdef _WIN32
    // The job's thread holds a reference to this module (the trainer) until it ends, so a hot reload of the
    // plugins (docs/CONSOLE.md) that frees the trainer while a check runs leaves its code mapped until then.
    struct Job {
        std::function<void()> fn;
        HMODULE module;
    };
    static DWORD WINAPI JobThread(void* p) {
        auto* j = static_cast<Job*>(p);
        HMODULE m = j->module;
        j->fn();
        delete j;
        if (m) FreeLibraryAndExitThread(m, 0);
        return 0;
    }
    static void RunDetached(std::function<void()> fn) {
        auto* j = new Job{std::move(fn), nullptr};
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&JobThread), &j->module);
        if (HANDLE t = CreateThread(nullptr, 0, &JobThread, j, 0, nullptr)) {
            CloseHandle(t);
            return;
        }
        if (j->module) FreeLibrary(j->module);
        j->fn();  // no thread: run it here
        delete j;
    }
#else
    static void RunDetached(std::function<void()> fn) { std::thread(std::move(fn)).detach(); }
#endif
    static void Fail(Shared& s, const std::string& why) {
        {
            std::lock_guard<std::mutex> lock(s.m);
            s.error = why;
        }
        s.state = State::Failed;
        if (s.log) s.log("fro update: " + why);
    }
    static void DoCheck(Shared& s) {
        std::string body, err;
        int status = 0;
        if (!s.fetch(kLatestUrl, body, status, err)) {
            if (status == 404) {  // no release published yet
                s.state = State::NoRelease;
                if (s.log) s.log("fro update: no release published yet");
                return;
            }
            Fail(s, "check failed: " + err);
            return;
        }
        Release r = ParseRelease(body);
        const Version latest = ParseVersion(r.tag), current = ParseVersion(s.current);
        if (!latest.ok) {
            Fail(s, "check failed: no version in the answer");
            return;
        }
        bool any = false;
        for (const Target& t : s.targets) any = any || r.Find(t.asset);
        const bool newer = Newer(latest, current) && any;
        {
            std::lock_guard<std::mutex> lock(s.m);
            s.release = std::move(r);
        }
        s.state = newer ? State::Available : State::UpToDate;
        if (s.log) s.log("fro update: latest release " + TagOf(s) + (newer ? ", newer than v" : ", running v") + s.current);
    }
    static std::string TagOf(Shared& s) {
        std::lock_guard<std::mutex> lock(s.m);
        return s.release.tag;
    }
    static void DoInstall(Shared& s) {
        Release r;
        {
            std::lock_guard<std::mutex> lock(s.m);
            r = s.release;
        }
        struct Swap {
            std::string path, old;
            bool hadFile = false;
        };
        std::vector<std::pair<const Target*, std::string>> files;  // target, new contents
        for (const Target& t : s.targets) {
            const Asset* a = r.Find(t.asset);
            if (!a) continue;
            std::string data, err;
            int status = 0;
            if (!s.fetch(a->url, data, status, err)) return Fail(s, t.asset + " download failed: " + err);
            if (data.size() < 2 || data[0] != 'M' || data[1] != 'Z') return Fail(s, t.asset + " is not a Windows module");
            if (!a->sha256.empty() && s.hash(data) != a->sha256) return Fail(s, t.asset + " does not match GitHub's SHA-256");
            std::string current;
            if (ReadWhole(t.path, current) && current == data) continue;  // already this version
            files.emplace_back(&t, std::move(data));
        }
        std::vector<Swap> done;
        auto undo = [&done] {
            for (auto it = done.rbegin(); it != done.rend(); ++it) {
                DeleteFileA(it->path.c_str());
                if (it->hadFile) MoveFileExA(it->old.c_str(), it->path.c_str(), MOVEFILE_REPLACE_EXISTING);
            }
        };
        for (auto& [t, data] : files) {
            Swap sw;
            sw.path = t->path;
            const std::string fresh = t->path + ".new";
            if (!WriteWhole(fresh, data)) {
                DeleteFileA(fresh.c_str());
                undo();
                return Fail(s, "cannot write " + fresh);
            }
            sw.hadFile = GetFileAttributesA(t->path.c_str()) != INVALID_FILE_ATTRIBUTES;
            if (sw.hadFile) {
                for (unsigned n = GetTickCount(); sw.old.empty() || GetFileAttributesA(sw.old.c_str()) != INVALID_FILE_ATTRIBUTES; ++n)
                    sw.old = t->path + ".old-" + std::to_string(n);
                if (!MoveFileExA(t->path.c_str(), sw.old.c_str(), 0)) {
                    DeleteFileA(fresh.c_str());
                    undo();
                    return Fail(s, "cannot move the running " + t->asset + " aside");
                }
            }
            if (!MoveFileExA(fresh.c_str(), t->path.c_str(), MOVEFILE_REPLACE_EXISTING)) {
                if (sw.hadFile) MoveFileExA(sw.old.c_str(), t->path.c_str(), MOVEFILE_REPLACE_EXISTING);
                DeleteFileA(fresh.c_str());
                undo();
                return Fail(s, "cannot put the new " + t->asset + " in place");
            }
            done.push_back(sw);
        }
        s.state = State::Installed;
        if (s.log) s.log("fro update: " + r.tag + " installed (" + std::to_string(done.size()) + " file(s)); it runs at the next game start");
    }

    std::shared_ptr<Shared> s_;
};
#endif  // _WIN32

}  // namespace fro
