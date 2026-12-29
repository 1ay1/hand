// hand::proc — Windows.

#include <mayag/core/target.hpp>
#include <hand/core/proc.hpp>

#if MAYAG_OS_WINDOWS

#include <windows.h>
#include <objbase.h>     // CoInitializeEx (WIN32_LEAN_AND_MEAN leaves it out)
#include <shellapi.h>    // ShellExecuteW

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <utility>

namespace hand::proc {

namespace {

std::wstring widen(std::string_view s) {
    if (s.empty()) return {};
    const int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}
std::string narrow(std::wstring_view w) {
    if (w.empty()) return {};
    const int n = ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<std::size_t>(n), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

std::string exe_name_of(DWORD pid) {
    const HANDLE h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return {};
    wchar_t buf[MAX_PATH];
    DWORD n = MAX_PATH;
    std::string out;
    if (::QueryFullProcessImageNameW(h, 0, buf, &n)) {
        std::wstring p{buf, n};
        p = p.substr(p.find_last_of(L"\\/") + 1);
        if (p.size() > 4 && _wcsicmp(p.c_str() + p.size() - 4, L".exe") == 0) p.resize(p.size() - 4);
        out = narrow(p);
    }
    ::CloseHandle(h);
    return out;
}

}  // namespace

std::vector<Listener> tcp_listeners(bool* ok) {
    // GetExtendedTcpTable, loaded at runtime (iphlpapi is not otherwise
    // linked). The tables are declared here rather than pulling in
    // iphlpapi.h, whose include order fights windows.h.
    struct Row4 { DWORD state, laddr, lport, raddr, rport, pid; };
    struct Row6 { UCHAR laddr[16]; DWORD lscope, lport; UCHAR raddr[16]; DWORD rscope, rport, state, pid; };
    using Fn = DWORD(WINAPI*)(PVOID, PDWORD, BOOL, ULONG, int, ULONG);
    static const Fn get = [] {
        const HMODULE m = ::LoadLibraryExW(L"iphlpapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        return m ? reinterpret_cast<Fn>(reinterpret_cast<void*>(::GetProcAddress(m, "GetExtendedTcpTable"))) : nullptr;
    }();
    std::vector<Listener> out;
    if (ok) *ok = get != nullptr;
    if (!get) return out;
    constexpr int kListener = 3;   // TCP_TABLE_OWNER_PID_LISTENER
    std::map<DWORD, std::string> names;
    const auto name = [&](DWORD pid) -> const std::string& {
        auto it = names.find(pid);
        if (it == names.end()) it = names.emplace(pid, exe_name_of(pid)).first;
        return it->second;
    };
    for (const ULONG af : {ULONG{2} /*AF_INET*/, ULONG{23} /*AF_INET6*/}) {
        DWORD size = 0;
        (void)get(nullptr, &size, FALSE, af, kListener, 0);
        std::vector<unsigned char> buf(size + 1024);
        size = static_cast<DWORD>(buf.size());
        if (get(buf.data(), &size, FALSE, af, kListener, 0) != NO_ERROR) continue;
        const DWORD n = *reinterpret_cast<const DWORD*>(buf.data());
        for (DWORD i = 0; i < n; ++i) {
            DWORD lport = 0, pid = 0;
            if (af == 2) {
                const auto* row = reinterpret_cast<const Row4*>(buf.data() + sizeof(DWORD)) + i;
                lport = row->lport; pid = row->pid;
            } else {
                const auto* row = reinterpret_cast<const Row6*>(buf.data() + sizeof(DWORD)) + i;
                lport = row->lport; pid = row->pid;
            }
            const int port = static_cast<int>(((lport & 0xFF) << 8) | ((lport >> 8) & 0xFF));
            if (std::any_of(out.begin(), out.end(), [&](const Listener& l) { return l.port == port && l.pid == static_cast<int>(pid); })) continue;
            out.push_back({port, static_cast<int>(pid), name(pid)});
        }
    }
    return out;
}

std::vector<RawSession> putty_sessions(const std::string& root) {
    std::vector<RawSession> out;
    const std::wstring key = widen(root.empty() ? std::string{"Software\\SimonTatham\\PuTTY\\Sessions"} : root);
    HKEY sessions = nullptr;
    if (::RegOpenKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, KEY_READ, &sessions) != ERROR_SUCCESS) return out;
    wchar_t sub[512];
    for (DWORD i = 0;; ++i) {
        DWORD n = 512;
        if (::RegEnumKeyExW(sessions, i, sub, &n, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        HKEY s = nullptr;
        if (::RegOpenKeyExW(sessions, sub, 0, KEY_READ, &s) != ERROR_SUCCESS) continue;
        RawSession rs;
        // PuTTY URL-encodes session names ("My%20server")
        const std::string enc = narrow(sub);
        for (std::size_t k = 0; k < enc.size(); ++k) {
            if (enc[k] == '%' && k + 2 < enc.size()) { rs.name += static_cast<char>(std::strtol(enc.substr(k + 1, 2).c_str(), nullptr, 16)); k += 2; }
            else rs.name += enc[k];
        }
        wchar_t vname[256];
        BYTE data[4096];
        for (DWORD j = 0;; ++j) {
            DWORD vn = 256, dn = sizeof data, type = 0;
            if (::RegEnumValueW(s, j, vname, &vn, nullptr, &type, data, &dn) != ERROR_SUCCESS) break;
            if (type == REG_SZ || type == REG_EXPAND_SZ) {
                std::wstring v{reinterpret_cast<const wchar_t*>(data), dn / sizeof(wchar_t)};
                while (!v.empty() && v.back() == L'\0') v.pop_back();
                rs.values[narrow(vname)] = narrow(v);
            } else if (type == REG_DWORD && dn == 4) {
                rs.values[narrow(vname)] = std::to_string(*reinterpret_cast<const DWORD*>(data));
            }
        }
        ::RegCloseKey(s);
        out.push_back(std::move(rs));
    }
    ::RegCloseKey(sessions);
    return out;
}

namespace {
/// ShellExecute may hand the verb to a shell extension, which needs COM on
/// the calling thread (MSDN: "initialize COM before you call ShellExecute").
/// These run on mayag's world lane -- a worker, never the UI thread, because
/// waking a browser can take a second -- so the lane thread joins an STA
/// here, once per call, balanced.
void shell_open(const wchar_t* file, const wchar_t* args) {
    const HRESULT co = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    ::ShellExecuteW(nullptr, L"open", file, args, nullptr, SW_SHOWNORMAL);
    if (SUCCEEDED(co)) ::CoUninitialize();
}
}  // namespace

void open_url(const std::string& url) {
    // the registered handler for the scheme (the default browser for http)
    shell_open(widen(url).c_str(), nullptr);
}

// (a toast needs an AppUserModelID and a registered shortcut: not yet; the
// caller shows its own card)
bool notify(const DesktopNote&) { return false; }

std::string host_name() {
    wchar_t buf[256];
    DWORD n = 256;
    if (::GetComputerNameW(buf, &n)) return narrow({buf, n});
    const char* c = std::getenv("COMPUTERNAME");
    return c ? c : "";
}

}  // namespace hand::proc

#endif  // _WIN32
