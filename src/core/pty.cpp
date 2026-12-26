// hand::Pty — forkpty + nonblocking I/O. (POSIX; see pty_win.cpp for ConPTY.)

#include <mayag/core/target.hpp>
#include <hand/core/pty.hpp>

#if !MAYAG_OS_WINDOWS

#include <cerrno>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#if MAYAG_OS_APPLE || MAYAG_OS_FREEBSD || MAYAG_OS_OPENBSD || MAYAG_OS_NETBSD
#include <util.h>
#else
#include <pty.h>
#endif
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>
#if MAYAG_OS_APPLE
#include <libproc.h>
#include <sys/sysctl.h>
#endif

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <vector>

#include <hand/core/kept.hpp>

namespace hand {

/// A child starts with the signals a terminal's program expects: every
/// disposition default and nothing blocked. Ignored signals survive exec, so
/// without this a hand started where SIGINT is ignored (a `cmd &` from a
/// script, nohup, some launchers) gave shells that ctrl-C could not stop --
/// the tty sent SIGINT and `yes` shrugged. Async-signal-safe: fork child only.
void reset_signals() noexcept {
    struct sigaction dfl{};
    dfl.sa_handler = SIG_DFL;
    sigemptyset(&dfl.sa_mask);
    for (int s = 1; s < NSIG; ++s)
        if (s != SIGKILL && s != SIGSTOP) (void)::sigaction(s, &dfl, nullptr);
    sigset_t none;
    sigemptyset(&none);
    (void)::sigprocmask(SIG_SETMASK, &none, nullptr);
}

Pty::~Pty() {
    if (kept >= 0) {   // the keeper's program: let go of our fd, tell it, never signal
        if (master >= 0) ::close(master);
        kept::release(kept);
        return;
    }
    if (master >= 0) ::close(master);
    if (child > 0 && !reaped.read([](const bool& r) { return r; })) {
        ::kill(child, SIGHUP);
        (void)::waitpid(child, nullptr, WNOHANG);
    }
}

Pty::Started Pty::adopt(const PtyAdopt& a) {
    if (a.handles.empty() || a.handles.front() < 0) {
        for (std::intptr_t h : a.handles)
            if (h >= 0) ::close(static_cast<int>(h));
        if (a.kept >= 0) kept::release(a.kept);
        return {};
    }
    const int fd = static_cast<int>(a.handles.front());
    ::fcntl(fd, F_SETFD, FD_CLOEXEC);
    ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
#ifdef SO_NOSIGPIPE
    {   // (put_now: where send() has no flag for it; a pty is no socket and takes none)
        const int one = 1;
        (void)::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
    }
#endif
    for (std::size_t i = 1; i < a.handles.size(); ++i) ::close(static_cast<int>(a.handles[i]));
    return Started{fd, a.pid, a.kept};
}

void pty_pause(int /*fd*/, std::string& /*out*/) {}   // nothing is ever in flight: reads happen when poll says

std::vector<std::intptr_t> pty_handles(int fd) {
    if (fd < 0) return {};
    return {fd};
}

const char* pty_kind() noexcept { return "posix"; }

std::string Pty::resolve_shell(std::string shell) {
    if (shell.empty()) {
        const char* s = std::getenv("SHELL");
        shell = (s != nullptr && *s != '\0') ? s : "/bin/sh";
    }
    return shell;
}

Pty::Started Pty::start(const PtySpec& spec) {
    const std::string shell = resolve_shell(spec.shell);
    const auto& env = spec.env;
    const auto& args = spec.args;
    const auto& cwd = spec.cwd;
    winsize ws{};
    ws.ws_col = static_cast<unsigned short>(spec.cols);
    ws.ws_row = static_cast<unsigned short>(spec.rows);
    int fd = -1;
    const pid_t pid = ::forkpty(&fd, nullptr, nullptr, &ws);
    if (pid < 0) return {};
    if (pid == 0) {
        // child: a clean terminal environment, then the shell
        ::setenv("TERM", "xterm-256color", 1);
        ::setenv("COLORTERM", "truecolor", 1);
        ::setenv("TERM_PROGRAM", "hand", 1);
        // hand holds a DEC 2026 frame until it closes (term.cpp), so a program that
        // paints in synchronized frames shows each whole -- no half-drawn spinner or
        // tape between its erase and its redraw. Programs find that out from the
        // environment (maya's env_supports_synchronized_output knows no "hand"), so say it.
        ::setenv("MAYA_FORCE_SYNC", "1", 0);
        ::unsetenv("COLUMNS");
        ::unsetenv("LINES");
        // The line discipline knows input is UTF-8 (as foot, alacritty and
        // kitty set it): backspace at a cooked-mode prompt (`read`, `cat`)
        // erases a whole multibyte character, not its last byte.
#ifdef IUTF8
        if (termios t{}; ::tcgetattr(STDIN_FILENO, &t) == 0) {
            t.c_iflag |= IUTF8;
            (void)::tcsetattr(STDIN_FILENO, TCSANOW, &t);
        }
#endif
        reset_signals();
        for (const auto& [k, v] : env) ::setenv(k.c_str(), v.c_str(), 1);
        if (!cwd.empty() && ::chdir(cwd.c_str()) != 0) { /* keep the inherited directory */ }
        const char* argv0 = std::strrchr(shell.c_str(), '/');
        argv0 = argv0 != nullptr ? argv0 + 1 : shell.c_str();
        std::vector<char*> av;
        av.push_back(const_cast<char*>(argv0));
        for (const auto& a : args) av.push_back(const_cast<char*>(a.c_str()));
        av.push_back(nullptr);
        ::execvp(shell.c_str(), av.data());
        ::execlp("/bin/sh", "sh", static_cast<char*>(nullptr));
        ::_exit(127);
    }
    ::fcntl(fd, F_SETFL, ::fcntl(fd, F_GETFL) | O_NONBLOCK);
    ::fcntl(fd, F_SETFD, FD_CLOEXEC);
    return {fd, pid};
}

namespace {
enum class Put { all, some, none, gone };
#ifdef MSG_NOSIGNAL
constexpr int kNoSignal = MSG_NOSIGNAL;
#else
constexpr int kNoSignal = 0;   // (SO_NOSIGPIPE, set where the descriptor was taken: Pty::adopt)
#endif
/// As much of the waiting input as the pty takes now. The lock is held for
/// the (nonblocking) writes only: two writers' bytes never interleave.
///
/// A tab the keeper carries from another machine is a socket here, not a
/// pty, and the keeper closes its end when the tab's link goes. A pty
/// written to after its program left says EIO; a socket raises SIGPIPE,
/// and nothing of a window ignores that -- a key typed in the moment
/// between the link going and the window reading that it had was the end
/// of the window and every tab in it. So: send(), which says EPIPE; a pty
/// is no socket, and is written as ever.
Put put_now(int pty, mayag::Cell<PtyUnsent>& cell) {
    return cell.with([](PtyUnsent& u, int fd) {
        bool moved = false;
        while (u.at < u.bytes.size()) {
            ssize_t n = ::send(fd, u.bytes.data() + u.at, u.bytes.size() - u.at, kNoSignal);
            if (n < 0 && errno == ENOTSOCK) n = ::write(fd, u.bytes.data() + u.at, u.bytes.size() - u.at);
            if (n > 0) { u.at += static_cast<std::size_t>(n); moved = true; continue; }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && errno == EAGAIN) {
                if (u.at * 2 >= u.bytes.size()) { u.bytes.erase(0, u.at); u.at = 0; }
                return moved ? Put::some : Put::none;
            }
            u = {};
            return Put::gone;
        }
        u = {};
        return Put::all;
    }, pty);
}
constexpr std::size_t kMaxUnsent = 64u << 20;   ///< a program that never reads must not take the memory too
}  // namespace

void Pty::write(std::string_view bytes) const {
    if (master < 0 || bytes.empty()) return;
    unsent.with([](PtyUnsent& u, int fd, std::string more) {
        // ctrl-C at a program that is not reading: what waits for it goes, as
        // the tty's own queue does -- else the interrupt waits behind a paste
        termios t{};
        if (more == "\x03" && !u.bytes.empty() && ::tcgetattr(fd, &t) == 0 && (t.c_lflag & ISIG) != 0) u = {};
        if (u.bytes.size() - u.at + more.size() <= kMaxUnsent) u.bytes += more;
    }, master, std::string{bytes});
    for (int stalls = 0; stalls < 5;) {
        const Put p = put_now(master, unsent);
        if (p == Put::all || p == Put::gone) return;
        stalls = p == Put::some ? 0 : stalls + 1;
        pollfd w{master, POLLOUT, 0};
        (void)::poll(&w, 1, 10);
    }
}

bool Pty::flush() const {
    const bool told = kept < 0 || kept::flush(kept);
    if (master < 0) return told;
    for (;;) {
        const Put p = put_now(master, unsent);
        if (p == Put::all || p == Put::gone) return told;
        pollfd w{master, POLLOUT, 0};   // it reads again: keep up with it
        if (p == Put::none || ::poll(&w, 1, 2) <= 0) return false;
    }
}

void Pty::resize(int cols, int rows, int px_w, int px_h) const {
    // the keeper sizes it (and keeps its own record of the size) -- unless it
    // is gone: the program runs on, and the pty is ours to size
    if (kept >= 0 && kept::resize(kept, cols, rows, px_w, px_h)) return;
    if (master < 0) return;
    winsize ws{};
    ws.ws_col = static_cast<unsigned short>(cols);
    ws.ws_row = static_cast<unsigned short>(rows);
    ws.ws_xpixel = static_cast<unsigned short>(px_w);
    ws.ws_ypixel = static_cast<unsigned short>(px_h);
    (void)::ioctl(master, TIOCSWINSZ, &ws);
}

bool pty_read(int fd, std::string& out, int timeout_ms) {
    pollfd p{fd, POLLIN, 0};
    const int r = ::poll(&p, 1, timeout_ms);
    if (r < 0) return errno == EINTR;
    if (r == 0) return true;   // timeout: nothing yet, still alive
    char buf[65536];
    for (;;) {
        const ssize_t n = ::read(fd, buf, sizeof buf);
        if (n > 0) { out.append(buf, static_cast<std::size_t>(n)); if (out.size() >= (1u << 20)) return true; continue; }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && errno == EAGAIN) return true;
        return false;   // EOF or EIO: the child closed the pty
    }
}

/// On POSIX the fd IS the waitable object; nothing to translate.
std::intptr_t pty_handle(int fd) { return fd; }

namespace {
#if MAYAG_OS_LINUX
/// The pty's output flags, read through the master (the slave's termios:
/// tty_mode_ioctl hands a master's TCGETS to its slave). false: unknown.
bool output_flags(int fd, bool& opost, bool& onlcr) {
    termios t{};
    if (::tcgetattr(fd, &t) != 0) return false;
    opost = (t.c_oflag & OPOST) != 0;
    onlcr = (t.c_oflag & ONLCR) != 0;
    return true;
}
bool set_onlcr(int fd, bool on) {
    termios t{};
    if (::tcgetattr(fd, &t) != 0) return false;
    if (((t.c_oflag & ONLCR) != 0) == on) return true;
    if (on) t.c_oflag |= ONLCR;
    else t.c_oflag &= ~static_cast<tcflag_t>(ONLCR);
    return ::tcsetattr(fd, TCSANOW, &t) == 0;
}
/// LF -> CR LF in out[from, end) (an LF already after a CR left alone).
void crlf(std::string& out, std::size_t from) {
    std::size_t add = 0;
    for (std::size_t i = from; i < out.size(); ++i) {
        const void* nl = std::memchr(out.data() + i, '\n', out.size() - i);
        if (nl == nullptr) break;
        i = static_cast<std::size_t>(static_cast<const char*>(nl) - out.data());
        if (i == 0 || out[i - 1] != '\r') ++add;
    }
    if (add == 0) return;
    std::size_t r = out.size();
    out.resize(out.size() + add);
    std::size_t w = out.size();
    while (r > from) {   // back to front, in place
        const char ch = out[--r];
        out[--w] = ch;
        if (ch == '\n' && (r == 0 || out[r - 1] != '\r')) out[--w] = '\r';
    }
}
std::int64_t now_ms() {
    timespec ts{};
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<std::int64_t>(ts.tv_sec) * 1000 + ts.tv_nsec / 1000000;
}
#endif
}  // namespace

LineFeeds::~LineFeeds() {
#if MAYAG_OS_LINUX
    if (cleared_) (void)set_onlcr(fd_, true);
#endif
}

bool LineFeeds::read(std::string& out) {
#if MAYAG_OS_LINUX
    // Translate while ONLCR is off with OPOST on -- once hand has cleared it
    // (a program may since have saved and restored that state).
    bool opost = true, onlcr = true;
    const bool translate = ever_ && output_flags(fd_, opost, onlcr) && opost && !onlcr;
    const std::size_t from = out.size();
    const bool alive = pty_read(fd_, out, 0);
    if (translate) crlf(out, from);
    // A flood: kBurst bytes inside kBurstMs. Take the line feeds over.
    const std::int64_t now = now_ms();
    if (now - burst_at_ms_ > kBurstMs) { burst_ = 0; burst_at_ms_ = now; }
    burst_ += out.size() - from;
    static const bool off = [] { const char* e = std::getenv("HAND_KERNEL_ONLCR"); return e != nullptr && *e == '1'; }();
    if (!off && !cleared_ && burst_ >= kBurst && output_flags(fd_, opost, onlcr) && opost && onlcr && set_onlcr(fd_, false)) {
        cleared_ = true;
        ever_ = true;
    }
    return alive;
#else
    return pty_read(fd_, out, 0);
#endif
}

bool LineFeeds::rest(std::string& out) {
#if MAYAG_OS_LINUX
    burst_ = 0;
    // As read() decides: once hand has cleared ONLCR, OPOST on and ONLCR off
    // means hand translates -- whether hand cleared it just now or a program
    // saved that state during a flood and restored it since.
    bool opost = true, onlcr = true;
    const bool translate = ever_ && output_flags(fd_, opost, onlcr) && opost && !onlcr;
    if (!cleared_ && !translate) return pty_read(fd_, out, 0);
    // Hand ONLCR back (or heal the restored copy): the kernel translates
    // again from here on.
    (void)set_onlcr(fd_, true);
    cleared_ = false;
    // What the kernel holds was written untranslated (CR CR LF for what it
    // translated after the switch back: drawn the same). Bounded: with
    // ONLCR on again the writer is ~100x slower than this drain.
    const std::size_t from = out.size();
    bool alive = true;
    for (int i = 0; i < 16 && alive; ++i) {
        const std::size_t before = out.size();
        alive = pty_read(fd_, out, 0);
        if (out.size() == before) break;
    }
    if (translate) crlf(out, from);
    return alive;
#else
    return pty_read(fd_, out, 0);
#endif
}

int Pty::reap() {
    if (reaped.read([](const bool& r) { return r; })) return -1;
    // not our child to wait for: the keeper says how it ended
    const int code = kept >= 0 ? kept::code(kept) : pty_reap(child);
    if (code >= 0) reaped.with([](bool& r) { r = true; });
    return code;
}

int pty_reap(pid_t pid) {
    if (pid <= 0) return -1;   // no child (a relayed tab): waitpid(-1) would take another tab's exit
    int status = 0;
    const pid_t r = ::waitpid(pid, &status, WNOHANG);
    if (r != pid) return -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

pid_t pty_foreground(int fd) {
    if (fd < 0) return -1;
    const pid_t pg = ::tcgetpgrp(fd);
    return pg > 0 ? pg : -1;
}

int pty_mode(int fd) {
    // through the master: the slave's termios (Linux hands a master's TCGETS
    // to its slave; the BSDs and macOS share one termios per pair)
    termios t{};
    if (fd < 0 || ::tcgetattr(fd, &t) != 0) return -1;
    const bool echo = (t.c_lflag & ECHO) != 0;
    const bool lines = (t.c_lflag & ICANON) != 0;
    int m = (echo ? 1 : 0) | (lines ? 2 : 0);
    if (lines && !echo) m |= 4;   // a line read unseen: a password
    return m;
}

std::string proc_name(pid_t pid) {
    if (pid <= 0) return {};
#if MAYAG_OS_APPLE
    char name[2 * MAXCOMLEN + 1] = {};
    if (::proc_name(pid, name, sizeof name) > 0) return name;
    return {};
#else
    std::ifstream f{"/proc/" + std::to_string(pid) + "/comm"};
    std::string n;
    std::getline(f, n);
    return n;
#endif
}

std::string proc_cwd(pid_t pid) {
    if (pid <= 0) return {};
#if MAYAG_OS_APPLE
    proc_vnodepathinfo vi{};
    if (::proc_pidinfo(pid, PROC_PIDVNODEPATHINFO, 0, &vi, sizeof vi) != static_cast<int>(sizeof vi)) return {};
    return vi.pvi_cdir.vip_path;
#elif MAYAG_OS_LINUX
    char buf[4096];
    const std::string link = "/proc/" + std::to_string(pid) + "/cwd";
    const ssize_t n = ::readlink(link.c_str(), buf, sizeof buf);
    if (n <= 0 || static_cast<std::size_t>(n) >= sizeof buf) return {};
    return std::string{buf, static_cast<std::size_t>(n)};
#else
    return {};
#endif
}

std::vector<std::string> proc_argv(pid_t pid) {
    std::vector<std::string> out;
    if (pid <= 0) return out;
#if MAYAG_OS_APPLE
    // KERN_PROCARGS2: argc, the exec path, padding, then argv[0..argc)
    int mib[3] = {CTL_KERN, KERN_PROCARGS2, static_cast<int>(pid)};
    std::size_t size = 0;
    if (::sysctl(mib, 3, nullptr, &size, nullptr, 0) != 0 || size < sizeof(int)) return out;
    std::vector<char> buf(size);
    if (::sysctl(mib, 3, buf.data(), &size, nullptr, 0) != 0 || size < sizeof(int)) return out;
    int argc = 0;
    std::memcpy(&argc, buf.data(), sizeof argc);
    std::size_t p = sizeof argc;
    while (p < size && buf[p] != '\0') ++p;   // the exec path
    while (p < size && buf[p] == '\0') ++p;   // padding
    for (int i = 0; i < argc && p < size; ++i) {
        const std::size_t s = p;
        while (p < size && buf[p] != '\0') ++p;
        out.emplace_back(buf.data() + s, p - s);
        ++p;
    }
#else
    std::ifstream f{"/proc/" + std::to_string(pid) + "/cmdline", std::ios::binary};
    std::string a;
    while (std::getline(f, a, '\0')) out.push_back(a);
#endif
    return out;
}

std::vector<pid_t> proc_ids() {
    std::vector<pid_t> out;
#if MAYAG_OS_APPLE
    out.resize(static_cast<std::size_t>(std::max(::proc_listallpids(nullptr, 0), 0)) + 64);   // (some may start meanwhile)
    const int n = ::proc_listallpids(out.data(), static_cast<int>(out.size() * sizeof(pid_t)));
    out.resize(static_cast<std::size_t>(std::max(n, 0)));
#else
    std::error_code ec;
    for (std::filesystem::directory_iterator it{"/proc", ec}, end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (std::ranges::all_of(name, [](char c) { return c >= '0' && c <= '9'; })) out.push_back(static_cast<pid_t>(std::atoi(name.c_str())));
    }
#endif
    return out;
}

void spawn_detached(const std::vector<std::string>& argv) {
    if (argv.empty() || argv[0].empty()) return;
    const pid_t pid = ::fork();
    if (pid < 0) return;
    if (pid == 0) {
        reset_signals();
        ::setsid();
        if (::fork() != 0) ::_exit(0);   // the grandchild is adopted by init
        const int null = ::open("/dev/null", O_RDWR);
        if (null >= 0) { ::dup2(null, 0); ::dup2(null, 1); ::dup2(null, 2); }
        std::vector<char*> av;
        for (const auto& a : argv) av.push_back(const_cast<char*>(a.c_str()));
        av.push_back(nullptr);
        ::execvp(av[0], av.data());
        ::_exit(127);
    }
    (void)::waitpid(pid, nullptr, 0);   // the intermediate child exits at once
}

}  // namespace hand

#endif  // !_WIN32
