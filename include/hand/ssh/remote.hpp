#pragma once
// hand::remote — one connection per host, shared by every tab hand opens there.
//
// An SSH handshake is several round trips (TCP, key exchange, auth); over a
// real link it is the slow part of opening a tab. So hand opens ONE
// connection per host (OpenSSH's ControlMaster) and runs every tab, pane and
// link check over it as another channel: a second tab on a host opens at
// once, and asks for no second password.
//
//   control_dir()        ~/.cache/hand/ssh, owner-only: the sockets
//   ssh_args             argv for a host with the shared connection, batch
//                        mode (a host wanting a password says so, never hangs)
//   warm(h)              make sure the connection is up (cheap when it is)
//   exec(h, cmd, in)     run a shell command on the host (a link's round trip)
//   sh_quote(s)          a word for the remote shell
//
// Windows' OpenSSH has no ControlMaster: there everything still works, each
// tab just pays its own handshake. A ~/.ssh/config that sets its own
// ControlPath (HostBook::sets_control) is used as is.
//
// Blocking: the app calls these from tasks.

#include <hand/core/proc.hpp>
#include <hand/ssh/hosts.hpp>

#include <string>
#include <string_view>
#include <vector>

namespace hand::remote {

/// Where the shared connections' sockets live ("" where there are none).
[[nodiscard]] std::string control_dir();
/// The options that put a connection on the shared one ({} when the
/// platform or the user's own config says otherwise).
[[nodiscard]] std::vector<std::string> control_opts(const HostBook& book);

/// The options that make a connection answer keys as fast as the link
/// allows, unless the user's config sets them itself:
///   IPQoS=ef                     every packet marked interactive (Wi-Fi's
///                                voice queue), whichever ssh started the shared
///                                connection (a background -N master and a -T
///                                relay are otherwise marked bulk)
///   ObscureKeystrokeTiming=no    OpenSSH 9.5+ holds each key for up to 20 ms
///                                and sends decoys; measured on a LAN: 12 ms
///                                median key-to-echo against 2 ms without
/// Asks the local ssh once whether it knows the second (an older one would
/// refuse to connect); blocking the first time (a few ms).
[[nodiscard]] std::vector<std::string> latency_opts(const HostBook& book);
/// ssh options for a keeper's link to a place: compressed. A tab brought
/// from there comes as its whole screen and history -- megabytes of text
/// that pack to a tenth (measured on kept tabs: 0.8-6.3 MB to 76-350 KB);
/// on a 100 Mbit LAN 100 MB of build output took 5.5 s with it and 8.6 s
/// without. Empty when ~/.ssh/config sets Compression itself.
[[nodiscard]] std::vector<std::string> bulk_opts(const HostBook& book);

/// `ssh [options] destination` for `h` (append the remote command).
[[nodiscard]] std::vector<std::string> ssh_args(const Host& h, const HostBook& book);

/// Bring the shared connection up ("" fine, else why, for a person).
/// A live one answers in a few ms; a new one costs one handshake.
[[nodiscard]] std::string warm(const Host& h, const HostBook& book);
/// Is the host's shared connection up? Only asks the local socket (a few ms,
/// never a login attempt, so polling it can't trip a server's fail2ban).
[[nodiscard]] bool shared_up(const Host& h, const HostBook& book);
/// An explain()ed error that means "this host needs a password typed".
[[nodiscard]] bool needs_password(std::string_view explained);

/// Close the host's shared connection (a dead one: the next action reconnects).
void drop(const Host& h, const HostBook& book);

/// Run `command` (a /bin/sh line) on the host; `in` goes to its stdin.
/// Over a pooled channel (a remote `sh -s` kept open: ~3 ms a request on a
/// warm link instead of a new ssh and login shell, 40-65 ms); the one-off
/// ssh where channels can't be kept (Windows) or for very large input.
[[nodiscard]] proc::Result exec(const Host& h, const HostBook& book, const std::string& command,
                                std::string_view in = {}, int timeout_ms = 20000);
/// Open a channel to `h` ahead of need ("" when one is ready).
[[nodiscard]] std::string warm_channel(const Host& h, const HostBook& book);

/// `s` as one word for a POSIX shell: 'it'\''s'.
[[nodiscard]] std::string sh_quote(std::string_view s);

/// ssh's stderr and exit code -> a sentence ("" when it is fine).
[[nodiscard]] std::string explain(std::string_view err, int code);

}  // namespace hand::remote
