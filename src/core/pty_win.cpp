// hand::Pty — ConPTY.
//
// The Windows half of the pty. Shape-compatible with the POSIX half: the app
// still sees an opaque `int fd` and an `int pid`, and still calls pty_read /
// pty_reap / pty_foreground. The mapping is:
//
//   fd   → the read end of the ConPTY output pipe (a HANDLE, via a table)
//   pid  → the child's real PID (looked up for name/argv via NtQuery)
//
// A ConPTY session is four objects: an input pipe we write to, an output pipe
// we read from, the HPCON itself, and the child process. They must be torn
// down in that order or conhost leaks; `~Pty` owns that order.
//
// Handles do not fit in an int, so sessions live in a small table and `fd` is
// an index into it. That keeps hand/core/pty.hpp free of windows.h, which is
// what lets the rest of the app stay POSIX-shaped.

#include <mayag/core/target.hpp>
#include <hand/core/pty.hpp>

#if MAYAG_OS_WINDOWS

#include <hand/core/kept.hpp>
#include <hand/core/platform.hpp>

#include <windows.h>
#include <winternl.h>   // NtOpenFile's types: ConDrv, for the pseudoconsole host

#include <shlwapi.h>    // PathMatchSpecA — Win32's fnmatch
#include <tlhelp32.h>   // process enumeration, for the foreground child
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <cwchar>
#include <filesystem>
#include <optional>
#include <string_view>
#include <string>
#include <vector>

namespace hand {
namespace {

/// One pty's handles, as numbers: what threads may copy. -1: none.
struct Ends {
    std::intptr_t in = -1;       ///< we write here → child's stdin
    std::intptr_t out = -1;      ///< child's stdout → we read here (an OVERLAPPED named pipe: waitable)
    std::intptr_t pc = 0;        ///< the HPCON; 0 until the host is up
    std::intptr_t proc = -1;
    /// Held only while start() runs, or for good if the spawn
    /// failed: then the error text sits in the pipe and the reader never
    /// sees EOF, so the tab stays open showing it (as a sync failure did).
    std::intptr_t out_w = -1;
    /// Manual-reset; signalled when the read in flight completes. What the
    /// reader sleeps on, so output wakes it the instant it lands.
    std::intptr_t ev = 0;
    unsigned long pid = 0;
    bool used = false;
};
std::intptr_t num(HANDLE h) { return reinterpret_cast<std::intptr_t>(h); }
HANDLE handle(std::intptr_t n) { return reinterpret_cast<HANDLE>(n); }
void close_end(std::intptr_t n) {
    if (n != -1 && n != 0) ::CloseHandle(handle(n));
}

/// The read always in flight on `out`. The slot's reader thread's alone (and
/// start()'s before there is one, ~Pty's once it is gone): never shared, so
/// not in the table.
struct InFlight {
    OVERLAPPED ov{};
    bool pending = false;                ///< a read was issued and not yet harvested
    std::array<char, 65536> rbuf{};
};

// 64 concurrent ptys is far more than tabs anyone opens, and a fixed table
// means an `fd` stays valid for the process lifetime (no ABA on reuse within
// a frame). Tasks start tabs and the world lane closes them while the UI
// thread asks after them: everyone gets a copy of the numbers.
constexpr int kMaxSessions = 64;
using Table = std::array<Ends, kMaxSessions>;
mayag::Cell<Table> g_table;
std::array<InFlight, kMaxSessions> g_reads{};

/// A pid stand-in while the shell is still being started: negative, so it
/// is never a real pid, and it names the slot so pty_reap can find it.
constexpr int pending_pid(int slot) { return -(slot + 2); }
constexpr int slot_of_pending(int pid) { return -pid - 2; }

/// fd's handles; nullopt when it is no open pty.
std::optional<Ends> ends_of(int fd) {
    if (fd < 0 || fd >= kMaxSessions) return std::nullopt;
    const Ends e = g_table.read([](const Table& t, int i) { return t[static_cast<std::size_t>(i)]; }, fd);
    return e.used ? std::optional{e} : std::nullopt;
}
/// Take a free slot for `e`; -1 when there is none.
int take_slot(Ends e) {
    return g_table.with([](Table& t, Ends mine) {
        for (int i = 0; i < kMaxSessions; ++i)
            if (Ends& s = t[static_cast<std::size_t>(i)]; !s.used) {
                s = mine;
                s.used = true;
                return i;
            }
        return -1;
    }, e);
}
/// What slot `i` holds from now on (an unused Ends: it is free again).
void put_slot(int i, Ends e) {
    g_table.with([](Table& t, int at, Ends now) { t[static_cast<std::size_t>(at)] = now; }, i, e);
}
InFlight& read_of(int fd) { return g_reads[static_cast<std::size_t>(fd)]; }

// ── the pseudoconsole host ───────────────────────────────────────────────────
// The inbox ConPTY (kernel32's CreatePseudoConsole) repaints its whole
// viewport after every resize, reflowed by ITS rules: a window drag doubled
// lines in the scrollback and cut the head off a line wrapped across the top
// of the screen. Windows Terminal and WezTerm ship Microsoft's current host
// instead (OpenConsole.exe, Microsoft.Windows.Console.ConPTY, MIT), which
// leaves reflow to the terminal. hand stays ONE binary: OpenConsole is
// embedded as a resource and extracted once per version to
// %LOCALAPPDATA%\hand\conpty\<ver>\, and conpty.dll -- only a launcher --
// is replaced by the few lines below (src/winconpty/winconpty.cpp upstream).
// The ladder, best first:
//   bundled  embedded OpenConsole, verified byte-for-byte against the resource
//            and held open deny-write so it cannot change under us
//   system   the inbox conhost.exe started by us with --resizeQuirk, which
//            kernel32 never passes (Windows 11+; older parsers would take an
//            unknown flag for the client command line)
//   inbox    kernel32's own: repaints on resize (hand then settles + rewinds)
// HAND_CONPTY=bundled|system|inbox pins one (for tests and bisecting).
enum class Host { bundled, system, inbox };

/// The HPCON ABI (winconpty.h): kernelbase reads this when a child is
/// attached with PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, so layout is fixed.
struct PseudoConsole {
    HANDLE signal;      ///< our end of the signal pipe (resize packets)
    HANDLE reference;   ///< \Reference on the ConDrv server: keeps the host alive
    HANDLE host;        ///< the host process
};

#ifndef OBJ_INHERIT
#define OBJ_INHERIT 0x00000002L
#endif
#ifndef OBJ_CASE_INSENSITIVE
#define OBJ_CASE_INSENSITIVE 0x00000040L
#endif
constexpr ULONG kSyncIoNonAlert = 0x00000020;   // FILE_SYNCHRONOUS_IO_NONALERT

FARPROC ntdll(const char* fn) { return ::GetProcAddress(::GetModuleHandleW(L"ntdll.dll"), fn); }

/// NtOpenFile on a ConDrv object (server/DeviceHandle.cpp upstream).
HANDLE condrv(const wchar_t* name, ACCESS_MASK access, HANDLE parent, bool inherit, ULONG options) {
    using Open = LONG(NTAPI*)(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK, ULONG, ULONG);
    static const auto open = reinterpret_cast<Open>(reinterpret_cast<void*>(ntdll("NtOpenFile")));
    if (open == nullptr) return nullptr;
    std::wstring buf{name};   // UNICODE_STRING wants a mutable buffer
    UNICODE_STRING n{};
    n.Buffer = buf.data();
    n.Length = static_cast<USHORT>(buf.size() * sizeof(wchar_t));
    n.MaximumLength = static_cast<USHORT>(n.Length + sizeof(wchar_t));
    OBJECT_ATTRIBUTES oa{};
    oa.Length = sizeof oa;
    oa.RootDirectory = parent;
    oa.ObjectName = &n;
    oa.Attributes = OBJ_CASE_INSENSITIVE | (inherit ? OBJ_INHERIT : 0);
    IO_STATUS_BLOCK io{};
    HANDLE h = nullptr;
    const LONG st = open(&h, access, &oa, &io, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, options);
    return st >= 0 ? h : nullptr;
}

/// ConDrv may not be loaded yet on a machine that never opened a console.
void load_condrv() {
    using Set = LONG(NTAPI*)(ULONG, PVOID, ULONG);
    if (const auto set = reinterpret_cast<Set>(reinterpret_cast<void*>(ntdll("NtSetSystemInformation")))) {
        ULONG loaded = 1;   // SYSTEM_CONSOLE_INFORMATION{ .DriverLoaded = 1 }
        (void)set(132 /* SystemConsoleInformation */, &loaded, sizeof loaded);
    }
}

DWORD os_build() {
    using Get = LONG(NTAPI*)(PRTL_OSVERSIONINFOW);
    RTL_OSVERSIONINFOW v{};
    v.dwOSVersionInfoSize = sizeof v;
    const auto get = reinterpret_cast<Get>(reinterpret_cast<void*>(ntdll("RtlGetVersion")));
    return get != nullptr && get(&v) >= 0 ? v.dwBuildNumber : 0;
}

/// The embedded OpenConsole, extracted beside hand's other per-user files.
/// Empty when hand was built without it or the copy cannot be trusted.
std::wstring bundled_host() {
#ifdef HAND_CONPTY_VERSION
    HRSRC r = ::FindResourceW(nullptr, L"OPENCONSOLE", MAKEINTRESOURCEW(10) /* RT_RCDATA */);
    HGLOBAL g = r != nullptr ? ::LoadResource(nullptr, r) : nullptr;
    const auto* bytes = g != nullptr ? static_cast<const char*>(::LockResource(g)) : nullptr;
    const DWORD size = r != nullptr ? ::SizeofResource(nullptr, r) : 0;
    const wchar_t* base = ::_wgetenv(L"LOCALAPPDATA");
    if (bytes == nullptr || size == 0 || base == nullptr || *base == L'\0') return {};
    const std::wstring dir = std::wstring{base} + L"\\hand\\conpty\\" L"" HAND_CONPTY_VERSION;
    const std::wstring exe = dir + L"\\OpenConsole.exe";
    // Opened deny-write and never closed: what was checked is what runs.
    const auto pin = [&]() -> bool {
        const HANDLE f = ::CreateFileW(exe.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                       FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER len{};
        std::vector<char> have;
        DWORD got = 0;
        bool same = ::GetFileSizeEx(f, &len) != FALSE && len.QuadPart == size;
        if (same) {
            have.resize(size);
            same = ::ReadFile(f, have.data(), size, &got, nullptr) != FALSE && got == size &&
                   std::memcmp(have.data(), bytes, size) == 0;
        }
        if (!same) ::CloseHandle(f);
        return same;
    };
    if (pin()) return exe;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    const std::wstring tmp = exe + L"." + std::to_wstring(::GetCurrentProcessId()) + L".tmp";
    const HANDLE f = ::CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return {};
    DWORD wrote = 0;
    const bool ok = ::WriteFile(f, bytes, size, &wrote, nullptr) != FALSE && wrote == size;
    ::CloseHandle(f);
    if (!ok || ::MoveFileExW(tmp.c_str(), exe.c_str(), MOVEFILE_REPLACE_EXISTING) == FALSE) {
        ::DeleteFileW(tmp.c_str());
        // Another hand may have just written it: take theirs if it checks out.
    }
    return pin() ? exe : std::wstring{};
#else
    return {};
#endif
}

struct HostChoice {
    Host kind = Host::inbox;
    std::wstring exe;
};
const HostChoice& host() {
    static const HostChoice h = [] {
        const char* e = std::getenv("HAND_CONPTY");
        const std::string_view want = e != nullptr ? e : "";
        if (want == "inbox") return HostChoice{};
        if (want != "system")
            if (std::wstring exe = bundled_host(); !exe.empty()) return HostChoice{Host::bundled, std::move(exe)};
        if (want == "system" || os_build() >= 22000) {
            wchar_t sys[MAX_PATH];
            const UINT n = ::GetSystemDirectoryW(sys, MAX_PATH);
            if (n > 0 && n < MAX_PATH) return HostChoice{Host::system, std::wstring(sys, n) + L"\\conhost.exe"};
        }
        return HostChoice{};
    }();
    return h;
}

/// winconpty's _CreatePseudoConsole: a ConDrv server, a \Reference on it,
/// a signal pipe, and the host started headless on them.
HRESULT own_create(COORD size, HANDLE in, HANDLE out, HPCON* pc) {
    *pc = nullptr;
    if (size.X <= 0 || size.Y <= 0) return E_INVALIDARG;
    HANDLE server = condrv(L"\\Device\\ConDrv\\Server", GENERIC_ALL, nullptr, true, 0);
    if (server == nullptr) {
        load_condrv();
        server = condrv(L"\\Device\\ConDrv\\Server", GENERIC_ALL, nullptr, true, 0);
    }
    if (server == nullptr) return E_FAIL;
    HANDLE ref = condrv(L"\\Reference", GENERIC_READ | GENERIC_WRITE | SYNCHRONIZE, server, false, kSyncIoNonAlert);
    HANDLE sig_host = nullptr, sig_ours = nullptr, hin = nullptr, hout = nullptr;
    const HANDLE self = ::GetCurrentProcess();
    PROCESS_INFORMATION pi{};
    bool ok = ref != nullptr && ::CreatePipe(&sig_host, &sig_ours, nullptr, 0) != FALSE &&
              ::SetHandleInformation(sig_host, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) != FALSE &&
              ::DuplicateHandle(self, in, self, &hin, 0, TRUE, DUPLICATE_SAME_ACCESS) != FALSE &&
              ::DuplicateHandle(self, out, self, &hout, 0, TRUE, DUPLICATE_SAME_ACCESS) != FALSE;
    if (ok) {
        // bundled: widths measured per codepoint, as toe does (wcswidth), so
        // both sides wrap a line at the same column.
        const wchar_t* opts = host().kind == Host::bundled ? L"--textMeasurement wcswidth " : L"--resizeQuirk ";
        std::wstring cmd(host().exe.size() + 160, L'\0');
        const int n = std::swprintf(cmd.data(), cmd.size(), L"\"%ls\" --headless %ls--width %d --height %d --signal 0x%llx --server 0x%llx",
                                    host().exe.c_str(), opts, size.X, size.Y,
                                    static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(sig_host)),
                                    static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(server)));
        cmd.resize(n > 0 ? static_cast<std::size_t>(n) : 0);
        cmd.push_back(L'\0');
        STARTUPINFOEXW si{};
        si.StartupInfo.cb = sizeof si;
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = hin;
        si.StartupInfo.hStdOutput = hout;
        si.StartupInfo.hStdError = hout;
        // Only these four reach the host -- not whatever another tab's
        // tab's start (a jaal task) has made inheritable at this very moment.
        HANDLE inherit[4] = {server, hin, hout, sig_host};
        SIZE_T attr_size = 0;
        ::InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
        std::vector<char> attrs(attr_size);
        si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrs.data());
        ok = ::InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &attr_size) != FALSE;
        if (ok) {
            ok = ::UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit,
                                             sizeof inherit, nullptr, nullptr) != FALSE &&
                 ::CreateProcessW(host().exe.c_str(), cmd.data(), nullptr, nullptr, TRUE, EXTENDED_STARTUPINFO_PRESENT,
                                  nullptr, nullptr, &si.StartupInfo, &pi) != FALSE;
            ::DeleteProcThreadAttributeList(si.lpAttributeList);
        }
    }
    for (HANDLE h : {server, sig_host, hin, hout, pi.hThread})
        if (h != nullptr) ::CloseHandle(h);
    if (!ok) {
        for (HANDLE h : {ref, sig_ours})
            if (h != nullptr) ::CloseHandle(h);
        return HRESULT_FROM_WIN32(::GetLastError());
    }
    *pc = reinterpret_cast<HPCON>(new PseudoConsole{sig_ours, ref, pi.hProcess});
    return S_OK;
}

HRESULT pc_create(COORD size, HANDLE in, HANDLE out, HPCON* pc) {
    if (host().kind == Host::inbox) return ::CreatePseudoConsole(size, in, out, 0, pc);
    return own_create(size, in, out, pc);
}

void pc_resize(HPCON pc, COORD size) {
    if (host().kind == Host::inbox) {
        (void)::ResizePseudoConsole(pc, size);
        return;
    }
    const unsigned short packet[3] = {8 /* PTY_SIGNAL_RESIZE_WINDOW */, static_cast<unsigned short>(size.X),
                                      static_cast<unsigned short>(size.Y)};
    DWORD wrote = 0;
    (void)::WriteFile(reinterpret_cast<PseudoConsole*>(pc)->signal, packet, sizeof packet, &wrote, nullptr);
}

void pc_close(HPCON pc) {
    if (host().kind == Host::inbox) {
        ::ClosePseudoConsole(pc);
        return;
    }
    // Closing the signal pipe and the reference is the host's cue to exit.
    auto* p = reinterpret_cast<PseudoConsole*>(pc);
    for (HANDLE h : {p->signal, p->reference, p->host})
        if (h != nullptr && h != INVALID_HANDLE_VALUE) ::CloseHandle(h);
    delete p;
}
}  // namespace

bool pty_repaints_on_resize_now() { return host().kind == Host::inbox; }
namespace plat { bool pty_repaints_on_resize() { return pty_repaints_on_resize_now(); } }

namespace {

/// Quote one argv element the way the CRT's parser will unquote it.
/// Windows has no execv: the child gets a single string and splits it, so
/// hand must do the quoting that the POSIX side gets for free.
void append_arg(std::string& cmd, const std::string& arg) {
    if (!cmd.empty()) cmd.push_back(' ');
    const bool needs = arg.empty() || arg.find_first_of(" \t\n\v\"") != std::string::npos;
    if (!needs) {
        cmd += arg;
        return;
    }
    cmd.push_back('"');
    for (std::size_t i = 0;; ++i) {
        std::size_t slashes = 0;
        while (i < arg.size() && arg[i] == '\\') {
            ++i;
            ++slashes;
        }
        if (i == arg.size()) {
            cmd.append(slashes * 2, '\\');   // all escape the closing quote
            break;
        }
        if (arg[i] == '"') {
            cmd.append(slashes * 2 + 1, '\\');   // and escape the quote too
            cmd.push_back('"');
        } else {
            cmd.append(slashes, '\\');
            cmd.push_back(arg[i]);
        }
    }
    cmd.push_back('"');
}

/// The environment block for the child: ours, plus hand's overrides.
std::string make_env(const std::vector<std::pair<std::string, std::string>>& env) {
    std::vector<std::pair<std::string, std::string>> all = {
        {"TERM", "xterm-256color"}, {"COLORTERM", "truecolor"}, {"TERM_PROGRAM", "hand"}};
    for (const auto& kv : env) all.push_back(kv);

    std::string block;
    // Inherit everything we were given except the keys we are replacing and
    // the stale geometry COLUMNS/LINES, which confuse shells on resize.
    if (const LPWCH base = ::GetEnvironmentStringsW(); base != nullptr) {
        for (LPWCH p = base; *p != L'\0';) {
            const std::size_t wlen = ::wcslen(p);
            const int n = ::WideCharToMultiByte(CP_UTF8, 0, p, static_cast<int>(wlen), nullptr, 0, nullptr, nullptr);
            std::string entry(static_cast<std::size_t>(n), '\0');
            ::WideCharToMultiByte(CP_UTF8, 0, p, static_cast<int>(wlen), entry.data(), n, nullptr, nullptr);
            p += wlen + 1;

            const std::size_t eq = entry.find('=');
            if (eq == std::string::npos || eq == 0) continue;
            std::string key = entry.substr(0, eq);
            std::string upper = key;
            for (char& c : upper) c = static_cast<char>(::toupper(static_cast<unsigned char>(c)));
            if (upper == "COLUMNS" || upper == "LINES") continue;
            bool overridden = false;
            for (const auto& [k, v] : all)
                if (_stricmp(k.c_str(), key.c_str()) == 0) overridden = true;
            if (overridden) continue;
            block += entry;
            block.push_back('\0');
        }
        ::FreeEnvironmentStringsW(base);
    }
    for (const auto& [k, v] : all) {
        block += k;
        block.push_back('=');
        block += v;
        block.push_back('\0');
    }
    block.push_back('\0');   // the block's own terminator
    return block;
}

std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    const int n = ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string narrow(const std::wstring& w) {
    if (w.empty()) return {};
    const int n = ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<std::size_t>(n), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

}  // namespace

Pty::~Pty() {
    const auto e = ends_of(master);
    if (!e) return;
    if (kept >= 0) {   // the keeper's program: our handles go, the program stays
        std::string late;
        pty_pause(master, late);   // a read that landed but was never shown: the keeper's ring has it
        if (!late.empty()) tee(late);
        put_slot(master, Ends{.used = true});   // nobody finds a handle that is being closed
        for (const std::intptr_t h : {e->in, e->out, e->proc, e->ev}) close_end(h);
        put_slot(master, {});
        kept::release(kept);
        return;
    }
    put_slot(master, Ends{.used = true});   // nobody finds a handle that is being closed; the slot stays ours
    close_end(e->out_w);
    // Order matters: close our input end first so the shell sees EOF and
    // exits on its own, then the HPCON (which waits for conhost to drain),
    // then the handles. Closing the HPCON first can hang on a busy child.
    close_end(e->in);
    if (e->pc != 0) pc_close(reinterpret_cast<HPCON>(e->pc));
    if (InFlight& r = read_of(master); r.pending) {   // the kernel writes into rbuf until the read is gone
        DWORD got = 0;
        ::CancelIoEx(handle(e->out), &r.ov);
        (void)::GetOverlappedResult(handle(e->out), &r.ov, &got, TRUE);
        r.pending = false;
    }
    close_end(e->out);
    close_end(e->ev);
    if (e->proc != -1) {
        // The shell gets the chance to notice the closed pipe; if it is wedged
        // it is killed, because a leaked conhost outlives the window.
        if (::WaitForSingleObject(handle(e->proc), 250) == WAIT_TIMEOUT) ::TerminateProcess(handle(e->proc), 0);
        close_end(e->proc);
    }
    put_slot(master, {});   // last: until here nobody else gets the slot (or its read buffer)
}

std::string Pty::resolve_shell(std::string shell) {
    if (!shell.empty()) return shell;
    // No $SHELL on Windows. Prefer PowerShell 7 (pwsh) if the user has it,
    // then Windows PowerShell, then cmd — the same "best available" ladder a
    // Windows user expects, and all three drive ConPTY correctly.
    if (const char* s = std::getenv("HAND_SHELL"); s != nullptr && *s != '\0') return s;
    if (const char* c = std::getenv("COMSPEC"); c != nullptr && *c != '\0') {
        // COMSPEC is cmd.exe; only use it as the last resort below.
    }
    std::array<char, MAX_PATH> buf{};
    for (const wchar_t* cand : {L"pwsh.exe", L"powershell.exe"}) {
        wchar_t found[MAX_PATH];
        if (::SearchPathW(nullptr, cand, nullptr, MAX_PATH, found, nullptr) != 0) return narrow(found);
    }
    if (const char* c = std::getenv("COMSPEC"); c != nullptr && *c != '\0') return c;
    const UINT n = ::GetSystemDirectoryA(buf.data(), static_cast<UINT>(buf.size()));
    return n > 0 ? std::string(buf.data(), n) + "\\cmd.exe" : "cmd.exe";
}

namespace {
bool start_child(HPCON pc, const std::string& shell, const std::vector<std::pair<std::string, std::string>>& env,
                 const std::vector<std::string>& args, const std::string& cwd, HANDLE& proc_out, DWORD& pid_out);
}  // namespace

Pty::Started Pty::adopt(const PtyAdopt& a) {
    // {input, output, process}: the keeper's own pipes and child, duplicated
    // into this process. The output pipe was made overlapped, and a
    // duplicate shares that mode, so the reader waits on it as on its own.
    const auto give_up = [&]() -> Started {
        for (std::intptr_t h : a.handles)
            if (h != -1 && h != 0) ::CloseHandle(reinterpret_cast<HANDLE>(h));
        if (a.kept >= 0) kept::release(a.kept);
        return {};
    };
    if (a.handles.size() != 3 || std::ranges::find(a.handles, std::intptr_t{-1}) != a.handles.end()) return give_up();
    Ends e{.in = a.handles[0], .out = a.handles[1], .proc = a.handles[2], .pid = static_cast<unsigned long>(a.pid)};
    e.ev = num(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (e.ev == 0) return give_up();
    const int slot = take_slot(e);
    if (slot < 0) {
        close_end(e.ev);
        return give_up();
    }
    InFlight& r = read_of(slot);
    r.pending = false;
    r.ov = OVERLAPPED{};
    r.ov.hEvent = handle(e.ev);
    return Started{slot, a.pid, a.kept};
}

void pty_pause(int fd, std::string& out) {
    const auto e = ends_of(fd);
    if (!e || !read_of(fd).pending) return;
    InFlight& r = read_of(fd);
    ::CancelIoEx(handle(e->out), &r.ov);
    DWORD got = 0;
    if (::GetOverlappedResult(handle(e->out), &r.ov, &got, TRUE) != FALSE && got > 0) out.append(r.rbuf.data(), got);
    r.pending = false;
    ::ResetEvent(handle(e->ev));
}

std::vector<std::intptr_t> pty_handles(int fd) {
    const auto e = ends_of(fd);
    if (!e || e->in == -1 || e->out == -1 || e->proc == -1) return {};
    return {e->in, e->out, e->proc};
}

const char* pty_kind() noexcept { return "conpty"; }

Pty::Started Pty::start(const PtySpec& spec) {
    // "Ignore Ctrl-C" is inherited through CreateProcess. A launcher that set it
    // (a script host, CI, some shells) would hand it down to every shell hand
    // starts, and ctrl-C typed into a tab would then do nothing to a running
    // program. Clear it for hand, so its children start with the default.
    static const bool ctrl_c_default = (::SetConsoleCtrlHandler(nullptr, FALSE), true);
    (void)ctrl_c_default;
    const int cols = spec.cols, rows = spec.rows;
    std::string shell = spec.shell;
    const auto& env = spec.env;
    const auto& args = spec.args;
    const auto& cwd = spec.cwd;
    const int slot = take_slot({});
    if (slot < 0) return {};
    Ends s;   // filled here; the table gets it once the shell runs (nobody has this Pty yet)
    s.used = true;

    // Two pipes, crossed: conhost reads our input pipe and writes our output
    // pipe. We keep the far ends; the HPCON owns the near ones. Made HERE,
    // synchronously, so the pty is usable the moment spawn returns: the
    // reader can wait on `out`, keys typed early queue in `in`.
    //
    // The output pipe is a NAMED pipe opened for overlapped reads (as Windows
    // Terminal does): an anonymous pipe cannot be waited on, so it had to be
    // polled, and the poll's back-off (up to 16 ms once idle) sat between
    // every keystroke and its echo -- a 16 ms p50. Now a read is always in
    // flight and its event wakes the reader the moment conhost writes.
    HANDLE in_read = INVALID_HANDLE_VALUE, in_write = INVALID_HANDLE_VALUE, out_read = INVALID_HANDLE_VALUE, out_write = INVALID_HANDLE_VALUE;
    const auto overlapped_pipe = [&](HANDLE& rd, HANDLE& wr) {
        static mayag::IdSource serial;
        wchar_t name[96];
        std::swprintf(name, 96, L"\\\\.\\pipe\\hand-pty-%lu-%d-%llu", ::GetCurrentProcessId(), slot,
                      static_cast<unsigned long long>(serial.next()));
        rd = ::CreateNamedPipeW(name, PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                1, 0, 128 * 1024, 0, nullptr);
        if (rd == INVALID_HANDLE_VALUE) return false;
        wr = ::CreateFileW(name, GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (wr == INVALID_HANDLE_VALUE) { ::CloseHandle(rd); rd = INVALID_HANDLE_VALUE; return false; }
        return true;
    };
    s.ev = num(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
    const bool piped = s.ev != 0 && ::CreatePipe(&in_read, &in_write, nullptr, 0) != FALSE && overlapped_pipe(out_read, out_write);
    if (!piped) {
        for (const std::intptr_t h : {num(in_read), num(in_write), s.ev}) close_end(h);
        put_slot(slot, {});
        return {};
    }
    s.in = num(in_write);
    s.out = num(out_read);
    s.out_w = num(out_write);
    InFlight& r = read_of(slot);
    r.pending = false;
    r.ov = OVERLAPPED{};
    r.ov.hEvent = handle(s.ev);
    const COORD size{static_cast<SHORT>(cols > 0 ? cols : 80), static_cast<SHORT>(rows > 0 ? rows : 24)};
    const Started started{slot, static_cast<pid_t>(pending_pid(slot))};

    // conhost (~20 ms) and the shell's process (~30 ms), here and now. hand
    // starts no thread of its own for it: the app calls this from a jaal task
    // (fx::spawn is a Cmd::task), so the window draws meanwhile.
    const auto fail = [&](const std::string& what) {
        // The message goes down the output pipe, so it shows in the tab
        // exactly where the shell's first prompt would have.
        const std::string msg = "\x1b[31mhand: could not start a shell (" + what + ")\x1b[0m\r\n";
        DWORD w = 0;
        (void)::WriteFile(out_write, msg.data(), static_cast<DWORD>(msg.size()), &w, nullptr);
        put_slot(slot, s);   // out_w stays open: the message stays on screen
    };
    shell = resolve_shell(std::move(shell));
    HPCON pc = nullptr;
    const HRESULT hr = pc_create(size, in_read, out_write, &pc);
    // conhost dup'd both ends; ours is dead weight now and MUST be closed,
    // or the child never sees EOF when the pty goes away.
    ::CloseHandle(in_read);
    if (FAILED(hr) || pc == nullptr) {
        fail("CreatePseudoConsole");
        return started;
    }
    HANDLE proc = INVALID_HANDLE_VALUE;
    DWORD pid = 0;
    const bool ok = start_child(pc, shell, env, args, cwd, proc, pid);
    s.pc = reinterpret_cast<std::intptr_t>(pc);
    if (!ok) {
        fail(shell);
        return started;
    }
    s.proc = num(proc);
    s.pid = pid;
    close_end(s.out_w);   // conhost holds its own copy; EOF now follows the shell
    s.out_w = -1;
    put_slot(slot, s);
    return Started{slot, static_cast<pid_t>(pid)};
}

namespace {
/// Start `shell` attached to `pc`. Any thread.
bool start_child(HPCON pc, const std::string& shell, const std::vector<std::pair<std::string, std::string>>& env,
                 const std::vector<std::string>& args, const std::string& cwd, HANDLE& proc_out, DWORD& pid_out) {
    // The child is attached to the pty through a thread attribute, which is
    // how ConPTY replaces forkpty's "child inherits the slave side".
    STARTUPINFOEXW si{};
    si.StartupInfo.cb = sizeof si;
    // Critical: with bInheritHandles = TRUE the child would otherwise inherit
    // OUR stdin/stdout/stderr and prefer them over the pseudoconsole -- the
    // shell's output would go to hand's own stdout (or wherever it was
    // redirected) and the pty would stay silent while every API reported
    // success. Handing it explicit NULL handles leaves the pseudoconsole as
    // the only console it has.
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = nullptr;
    si.StartupInfo.hStdOutput = nullptr;
    si.StartupInfo.hStdError = nullptr;
    SIZE_T attr_size = 0;
    ::InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
    std::vector<char> attrs(attr_size);
    si.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrs.data());
    if (::InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &attr_size) == FALSE) return false;
    if (::UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_PSEUDOCONSOLE, pc, sizeof pc,
                                    nullptr, nullptr) == FALSE) {
        ::DeleteProcThreadAttributeList(si.lpAttributeList);
        return false;
    }

    std::string cmd;
    append_arg(cmd, shell);
    for (const auto& a : args) append_arg(cmd, a);

    std::wstring wcmd = widen(cmd);
    wcmd.push_back(L'\0');   // CreateProcessW writes into this buffer
    const std::wstring wcwd = widen(cwd);

    // The environment block is a run of NUL-separated entries ending in a
    // double NUL, so it CANNOT go through widen(): that stops at the first
    // NUL and would hand the child a one-variable environment. Convert it
    // entry by entry, and keep it in a named local -- a temporary's buffer
    // would be freed before CreateProcessW ever read it.
    std::wstring wenv;
    {
        const std::string block = make_env(env);
        std::size_t i = 0;
        while (i < block.size() && block[i] != '\0') {
            const std::size_t len = block.find('\0', i) - i;
            wenv += widen(block.substr(i, len));
            wenv.push_back(L'\0');
            i += len + 1;
        }
        wenv.push_back(L'\0');   // the block's own terminator
    }

    PROCESS_INFORMATION pi{};
    // bInheritHandles MUST be TRUE: the pseudoconsole attribute attaches the
    // child to conhost's end of our pipes by handle inheritance. With FALSE
    // every call still reports success, but the child quietly inherits the
    // PARENT's console instead -- output goes to hand's own stdout and the
    // pty stays silent forever.
    const BOOL ok = ::CreateProcessW(nullptr, wcmd.data(), nullptr, nullptr, TRUE,
                                     EXTENDED_STARTUPINFO_PRESENT | CREATE_UNICODE_ENVIRONMENT, wenv.data(),
                                     wcwd.empty() ? nullptr : wcwd.c_str(), &si.StartupInfo, &pi);
    ::DeleteProcThreadAttributeList(si.lpAttributeList);
    if (ok == FALSE) return false;

    ::CloseHandle(pi.hThread);
    proc_out = pi.hProcess;
    pid_out = pi.dwProcessId;
    return true;
}
}  // namespace

void Pty::write(std::string_view bytes) const {
    const auto s = ends_of(master);
    if (!s || s->in == -1) return;
    while (!bytes.empty()) {
        DWORD wrote = 0;
        if (::WriteFile(handle(s->in), bytes.data(), static_cast<DWORD>(bytes.size()), &wrote, nullptr) == FALSE) return;
        if (wrote == 0) return;   // pipe gone: drop, never hang the UI
        bytes.remove_prefix(wrote);
    }
}

bool Pty::flush() const {
    return kept < 0 || kept::flush(kept);   // (input: conhost reads its pipe whatever the program does)
}

void Pty::resize(int cols, int rows, int /*px_w*/, int /*px_h*/) const {
    if (kept >= 0) {   // the keeper owns the pseudoconsole (and keeps its own record of the size)
        (void)kept::resize(kept, cols, rows, 0, 0);
        return;
    }
    // ConPTY has no pixel geometry; cells are all it models.
    if (const auto s = ends_of(master); s && s->pc != 0)
        pc_resize(reinterpret_cast<HPCON>(s->pc), COORD{static_cast<SHORT>(cols > 0 ? cols : 80), static_cast<SHORT>(rows > 0 ? rows : 24)});
}

namespace {
/// Issue the next overlapped read on `out` unless one is in flight.
/// Reader thread only. False: the pipe is broken (conhost is gone).
bool arm(const Ends& e, InFlight& s) {
    if (s.pending) return true;
    s.ov.Offset = s.ov.OffsetHigh = 0;
    if (::ReadFile(handle(e.out), s.rbuf.data(), static_cast<DWORD>(s.rbuf.size()), nullptr, &s.ov) != FALSE ||
        ::GetLastError() == ERROR_IO_PENDING) {
        s.pending = true;   // done now or later, the event says when
        return true;
    }
    return false;
}

/// Take the in-flight read's bytes if it finished. 1: bytes taken (or a
/// zero-length completion), 0: still in flight, -1: the pipe is broken.
int harvest(const Ends& e, InFlight& s, std::string& out) {
    if (!s.pending) return 0;
    DWORD got = 0;
    if (::GetOverlappedResult(handle(e.out), &s.ov, &got, FALSE) == FALSE) {
        const DWORD err = ::GetLastError();
        if (err == ERROR_IO_INCOMPLETE) return 0;
        s.pending = false;
        return err == ERROR_MORE_DATA ? (out.append(s.rbuf.data(), s.rbuf.size()), 1) : -1;
    }
    s.pending = false;
    out.append(s.rbuf.data(), got);
    return 1;
}
}  // namespace

bool pty_read(int fd, std::string& out, int timeout_ms) {
    const auto s = ends_of(fd);
    if (!s || s->out == -1) return false;
    InFlight& r = read_of(fd);

    // Never blocks past timeout_ms: the reader thread owns the stop check.
    // Harvest the read in flight, then keep reading while reads complete at
    // once (a burst drains in one call), and leave one read in flight so the
    // next byte signals the event plat::wait_readable sleeps on.
    //
    // EOF: unlike a POSIX pty, ConPTY's output pipe does NOT break when the
    // shell exits -- conhost holds it open until ClosePseudoConsole -- so
    // `exit` left a dead tab (and a window that never closed). An empty pipe
    // whose shell has exited is EOF.
    const std::size_t before = out.size();
    const auto pump = [&]() -> bool {   // false: broken
        for (;;) {
            const int h = harvest(*s, r, out);
            if (h < 0) return false;
            if (h == 0 && r.pending) return true;   // in flight: the event will say
            if (out.size() - before >= (1u << 20)) return true;
            if (!arm(*s, r)) return false;
        }
    };
    if (!pump()) return out.size() > before;   // drained what was there; EOF next call
    if (out.size() > before) return true;
    const auto exited = [&] { return s->proc != -1 && ::WaitForSingleObject(handle(s->proc), 0) == WAIT_OBJECT_0; };
    // The shell's last bytes may still be in flight through conhost: give
    // them a moment before calling an exited shell's empty pipe EOF.
    const DWORD wait = exited() ? 15u : static_cast<DWORD>(std::max(timeout_ms, 0));
    if (wait == 0) return true;   // nothing yet, still alive
    (void)::WaitForSingleObject(handle(s->ev), wait);
    if (!pump()) return out.size() > before;
    if (out.size() > before) return true;
    return !exited();
}

std::intptr_t pty_handle(int fd) {
    // On Windows the thing to wait on is the in-flight read's event (armed
    // here, so the very first wait already has a read behind it).
    const auto s = ends_of(fd);
    if (!s || s->out == -1 || s->ev == 0) return -1;
    if (!arm(*s, read_of(fd))) ::SetEvent(handle(s->ev));   // broken: wake the reader now, its read reports EOF
    return s->ev;
}

// ConPTY re-renders the console itself: no line discipline to take over.
LineFeeds::~LineFeeds() = default;
bool LineFeeds::read(std::string& out) { return pty_read(fd_, out, 0); }
bool LineFeeds::rest(std::string& out) { return pty_read(fd_, out, 0); }

int Pty::reap() {
    if (reaped.read([](const bool& r) { return r; })) return -1;
    const int code = pty_reap(child);
    if (code >= 0) reaped.with([](bool& r) { r = true; });
    return code;
}

int pty_reap(pid_t pid) {
    // Find the session by pid so the process handle can be waited on; a bare
    // pid cannot be waited for without reopening it.
    if (pid == -1 || pid == 0) return -1;   // no child (a relayed tab)
    if (pid < -1) {
        // A pid captured while the shell was still starting (pending_pid):
        // the slot knows the real one by now. Not started yet, or the start
        // failed (its error stays on screen): still running.
        const auto s = ends_of(slot_of_pending(static_cast<int>(pid)));
        if (!s || s->proc == -1) return -1;
        pid = static_cast<pid_t>(s->pid);
    }
    // (the code is read under the lock: ~Pty takes the handle out before it closes it)
    const int known = g_table.read([](const Table& t, unsigned long who) {
        for (const Ends& s : t) {
            if (!s.used || s.proc == -1 || s.pid != who) continue;
            DWORD code = 0;
            if (::GetExitCodeProcess(handle(s.proc), &code) == FALSE || code == STILL_ACTIVE) return -1;
            return static_cast<int>(code);
        }
        return -2;
    }, static_cast<unsigned long>(pid));
    if (known != -2) return known;
    // Not ours (or already torn down): ask the OS directly.
    const HANDLE h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (h == nullptr) return 0;   // gone: treat as a clean exit
    DWORD code = 0;
    const BOOL ok = ::GetExitCodeProcess(h, &code);
    ::CloseHandle(h);
    if (ok == FALSE) return -1;
    return code == STILL_ACTIVE ? -1 : static_cast<int>(code);
}

int pty_mode(int) { return -1; }   // ConPTY does not say

pid_t pty_foreground(int fd) {
    // ConPTY has no notion of a foreground process group, so hand reports the
    // most recently started descendant of the shell instead: for "is a
    // program running right now" (the title, the ctrl-C hint) that is the
    // same answer in practice.
    const auto s = ends_of(fd);
    if (!s || s->pid == 0) return -1;

    const HANDLE snap = ::CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return -1;
    PROCESSENTRY32W e{};
    e.dwSize = sizeof e;
    DWORD best = 0;
    ULONGLONG newest = 0;
    if (::Process32FirstW(snap, &e) != FALSE) {
        do {
            if (e.th32ParentProcessID != s->pid) continue;
            const HANDLE h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.th32ProcessID);
            if (h == nullptr) continue;
            FILETIME c{}, x{}, k{}, u{};
            if (::GetProcessTimes(h, &c, &x, &k, &u) != FALSE) {
                const ULONGLONG t = (static_cast<ULONGLONG>(c.dwHighDateTime) << 32) | c.dwLowDateTime;
                if (t >= newest) {
                    newest = t;
                    best = e.th32ProcessID;
                }
            }
            ::CloseHandle(h);
        } while (::Process32NextW(snap, &e) != FALSE);
    }
    ::CloseHandle(snap);
    return best != 0 ? static_cast<pid_t>(best) : static_cast<pid_t>(s->pid);
}

std::string proc_name(pid_t pid) {
    if (pid <= 0) return {};
    const HANDLE h = ::OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(pid));
    if (h == nullptr) return {};
    wchar_t path[MAX_PATH] = {};
    DWORD n = MAX_PATH;
    const BOOL ok = ::QueryFullProcessImageNameW(h, 0, path, &n);
    ::CloseHandle(h);
    if (ok == FALSE || n == 0) return {};

    std::string full = narrow(std::wstring(path, n));
    const std::size_t slash = full.find_last_of("\\/");
    std::string name = slash == std::string::npos ? full : full.substr(slash + 1);
    // hand's callers compare against "fish", "nvim": drop the .exe so the
    // POSIX-shaped comparisons in the app keep working unchanged.
    if (name.size() > 4) {
        const std::string tail = name.substr(name.size() - 4);
        if (_stricmp(tail.c_str(), ".exe") == 0) name.resize(name.size() - 4);
    }
    return name;
}

// another process's cwd is in its PEB: not worth reading for a tab title
std::string proc_cwd(pid_t /*pid*/) { return {}; }

std::vector<pid_t> proc_ids() { return {}; }

std::vector<std::string> proc_argv(pid_t pid) {
    // A full argv needs the remote PEB (NtQueryInformationProcess +
    // ReadProcessMemory), which needs rights hand does not want to require.
    // The image name is what every caller actually uses, so report argv[0].
    std::vector<std::string> out;
    std::string n = proc_name(pid);
    if (!n.empty()) out.push_back(std::move(n));
    return out;
}

void spawn_detached(const std::vector<std::string>& argv) {
    if (argv.empty() || argv[0].empty()) return;
    std::string cmd;
    for (const auto& a : argv) append_arg(cmd, a);
    std::wstring wcmd = widen(cmd);
    wcmd.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;   // no console flash when opening a link
    PROCESS_INFORMATION pi{};
    // DETACHED_PROCESS + BREAKAWAY: the child outlives hand and never shares
    // our console or job, which is the double-fork/setsid equivalent.
    if (::CreateProcessW(nullptr, wcmd.data(), nullptr, nullptr, FALSE,
                         DETACHED_PROCESS | CREATE_BREAKAWAY_FROM_JOB | CREATE_NEW_PROCESS_GROUP, nullptr, nullptr,
                         &si, &pi) == FALSE) {
        // A job object may forbid breakaway; retry without it.
        wcmd = widen(cmd);
        wcmd.push_back(L'\0');
        if (::CreateProcessW(nullptr, wcmd.data(), nullptr, nullptr, FALSE,
                             DETACHED_PROCESS | CREATE_NEW_PROCESS_GROUP, nullptr, nullptr, &si, &pi) == FALSE)
            return;
    }
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);   // never waited on: no zombie to reap
}

}  // namespace hand

#endif  // _WIN32
