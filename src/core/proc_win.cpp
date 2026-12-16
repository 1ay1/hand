// hand::proc — Windows.

#include <mayag/core/target.hpp>
#include <hand/core/proc.hpp>

#if MAYAG_OS_WINDOWS

#include <windows.h>
#include <objbase.h>     // CoInitializeEx (WIN32_LEAN_AND_MEAN leaves it out)
#include <shellapi.h>    // ShellExecuteW

#include <cstdlib>
#include <string>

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
