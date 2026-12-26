#!/bin/sh
# A far tab over a link like the internet's, on one computer: a keeper here
# reaches a keeper "there" by a real ssh to an sshd of its own, through a veth
# pair with netem on both ends -- a real TCP that loses packets, is so many ms
# long and carries so much. `hand --slow-link` passes a keeper's bytes at a
# rate over a pipe: nothing of it is ever lost, and what a loss costs a stream
# (all behind it waits for the one packet) it never shows.
#
# Says what a key's echo in one tab there takes beside another tab's flood,
# and how much of the flood arrives (the keepers' checks' own measure, by
# HAND_CHECK_VIA) -- and what ssh alone brings of the same floods over the
# same link, where a key would wait behind all of it.
#
#   tools/bench/wan.sh [hand binary] [log]
#   DELAY=30ms   each way                 LOSS=0.5%   each way
#   RATE=20mbit  each way                 JITTER=     (netem reorders with it)
#   ROUNDS=1     all of it so many times  KEEP=1      leaves the folder (logs of both keepers)
#   LIVE=1       the live ssh checks instead (HAND_LIVE_SSH, suite 24: a window, its tabs,
#                60 frames a second from there). Their bounds are a LAN's, their shell
#                is not the one a login here has, and an sshd that is not root checks
#                no password: some of it says FAIL whatever hand does.
#   TRACE=1      HAND_LINK_TRACE in both keepers
#   ONE=1        the keeper here makes no second link to the place (a flooding tab's own
#                stream: what it does by itself, a few seconds into a flood)
#   FAR=path     another hand as the keeper there (an older release: it is the far
#                keeper that holds a flood to what the link carries)
#   RUN=         what runs the checks ("gdb -q -batch -ex run -ex bt --args")
#
# Nothing of the user's is touched: it runs in user, network, mount and pid
# namespaces of its own (no root), with keys of its own in a folder mounted
# over ~/.ssh in there, a /tmp of its own, and keepers of its own. Needs
# unprivileged user namespaces, iproute2 with netem, OpenSSH's sshd.
set -u
if [ "${1:-}" != --inside ]; then
    cd "$(dirname "$0")/../.." || exit 1
    bin=${1:-./build-rel/hand}
    case "$bin" in /*) ;; *) bin="$PWD/$bin" ;; esac
    [ -x "$bin" ] || { echo "no hand at $bin"; exit 1; }
    T=$(mktemp -d "${TMPDIR:-/tmp}/hand-wan.XXXXXX")
    log=${2:-$T/suite.log}
    mkdir -p "$T/ssh" "$T/bin" "$T/run" "$T/tmp"
    chmod 700 "$T/ssh" "$T/run"
    cp "$bin" "$T/bin/hand"
    if [ -n "${FAR:-}" ]; then cp "$FAR" "$T/bin/hand-far" || exit 1; fi
    ssh-keygen -q -t ed25519 -N '' -f "$T/hostkey" || exit 1
    ssh-keygen -q -t ed25519 -N '' -f "$T/ssh/id_ed25519" || exit 1
    cp "$T/ssh/id_ed25519.pub" "$T/ssh/authorized_keys"
    echo "10.99.0.2 $(cut -d' ' -f1-2 "$T/hostkey.pub")" > "$T/ssh/known_hosts"
    : > "$T/ssh/config"
    cat > "$T/sshd_config" <<EOF
Port 22
ListenAddress 10.99.0.2
HostKey $T/hostkey
PidFile none
AuthorizedKeysFile $T/ssh/authorized_keys
StrictModes no
UsePAM no
SetEnv PATH=$T/bin:/usr/local/bin:/usr/bin:/bin
Subsystem sftp internal-sftp
EOF
    uid=$(id -u) gid=$(id -g)
    unshare -Urnmpf --mount-proc --kill-child sh "$0" --inside "$T" "$uid" "$gid" &
    U=$!
    trap 'kill "$U" 2>/dev/null' INT TERM HUP   # (--kill-child: all in there goes with it)
    wait "$U"
    rc=$?
    [ "$log" = "$T/suite.log" ] || cp "$T/suite.log" "$log"
    ok=$(grep -c '^  ok' "$log"); bad=$(grep -c '^  FAIL' "$log")
    echo "wan ${DELAY:-30ms} each way${JITTER:+ +-$JITTER}, ${LOSS:-0.5%} lost, ${RATE:-20mbit}${ONE:+, one link}${FAR:+, there $("$FAR" --version)}: $ok ok, $bad FAIL (rc $rc)"
    grep -E "^plain ssh" "$T/plain.log"
    grep -E "FAIL|by HAND_CHECK_VIA|key to echo beside|the flood meanwhile|the flood at|gaps over two frames|gap median" "$log" | sed 's/^ *//' | cut -c1-260
    if [ -n "${KEEP:-}" ]; then echo "kept: $T"; else rm -rf "$T"; fi
    exit "$rc"
fi

T=$2 uid=$3 gid=$4 log=$T/suite.log
nap() { timeout "$1" tail -f /dev/null; }
# a /tmp of its own (the checks' folders there are named for their pid, and pids start
# over in here), with this run's folder where it was
case "$T" in /tmp/*) mkdir -p "$T/tmp/${T#/tmp/}" && mount --bind "$T" "$T/tmp/${T#/tmp/}" || exit 1 ;; esac
mount --rbind "$T/tmp" /tmp || exit 1
ip link set lo up
unshare -n tail -f /dev/null &
B=$!
i=0
until [ "$(readlink "/proc/$B/ns/net")" != "$(readlink /proc/self/ns/net)" ] || [ $i -ge 100 ]; do i=$((i + 1)); nap 0.02; done
there() { nsenter -t "$B" -n "$@"; }
shape="delay ${DELAY:-30ms} ${JITTER:-} loss ${LOSS:-0.5%} rate ${RATE:-20mbit}"
ip link add wan0 type veth peer name wan1 netns "$B" || exit 1
# (one packet at a time through netem: a 64 KB segment lost whole is no packet of any network)
ip link set wan0 gso_max_segs 1
there ip link set wan1 gso_max_segs 1
ip addr add 10.99.0.1/24 dev wan0 && ip link set wan0 up
there ip link set lo up
there ip addr add 10.99.0.2/24 dev wan1 && there ip link set wan1 up
# shellcheck disable=SC2086
tc qdisc add dev wan0 root netem $shape || exit 1
# shellcheck disable=SC2086
there tc qdisc add dev wan1 root netem $shape || exit 1
there sysctl -qw net.ipv4.ip_unprivileged_port_start=22
mount --bind "$T/ssh" "$HOME/.ssh" || exit 1
# (root's files are nobody's in there, and ssh reads no config of nobody's)
if [ -e /etc/ssh/ssh_config ]; then mount --bind "$T/ssh/config" /etc/ssh/ssh_config || exit 1; fi
# (an sshd that is not root gives a pty to its user's own group, and must find it there:
# ptys of our own, and no group "tty" to give them to)
mount -t devpts devpts /dev/pts -o newinstance,ptmxmode=0666,mode=0620 && mount --bind /dev/pts/ptmx /dev/ptmx || exit 1
grep -v '^tty:' /etc/group > "$T/group" && mount --bind "$T/group" /etc/group || exit 1
as_user="unshare -U --map-user=$uid --map-group=$gid"
# shellcheck disable=SC2086
there $as_user /usr/bin/sshd -D -e -f "$T/sshd_config" > "$T/sshd.log" 2>&1 &
i=0
# shellcheck disable=SC2086
until $as_user ssh -o BatchMode=yes -o ConnectTimeout=3 10.99.0.2 true 2>"$T/ssh.err" || [ $i -ge 20 ]; do i=$((i + 1)); nap 0.2; done
if [ $i -ge 20 ]; then
    echo "no ssh through the link:"; cat "$T/ssh.err" "$T/sshd.log"
    exit 2
fi
ping -c 5 -i 0.2 -q 10.99.0.2 | tail -1
# what ssh alone brings of the floods, compressed as a keeper's link is: 5 s of each, from its first byte
# shellcheck disable=SC2086
for f in "" " 180"; do
    n=$($as_user ssh -T -o BatchMode=yes -o Compression=yes 10.99.0.2 "$T/bin/hand --lines 400000000$f" 2>/dev/null | { head -c 1 > /dev/null; timeout 5 cat | wc -c; })
    echo "plain ssh, compressed, hand --lines 400000000$f: $((n / 5000)) KB/s" >> "$T/plain.log"
done
cd "$T" || exit 1
if [ -n "${TRACE:-}" ]; then export HAND_LINK_TRACE=1; fi
if [ -n "${ONE:-}" ]; then export HAND_CHECK_ONE_LINK=1; fi
if [ -n "${FAR:-}" ]; then export HAND_CHECK_FAR="$T/bin/hand-far"; fi
if [ -n "${LIVE:-}" ]; then
    export HAND_LIVE_SSH=10.99.0.2 HAND_ONLY_SUITE=24 HAND_LIVE_ROUNDS="${ROUNDS:-1}"
else
    export HAND_CHECK_VIA="ssh -T -o BatchMode=yes -o Compression=yes 10.99.0.2" HAND_ONLY_SUITE="${ONLY:-22}" HAND_CHECK_ROUNDS="${ROUNDS:-1}"
fi
# shellcheck disable=SC2086
XDG_RUNTIME_DIR=$T/run $as_user timeout "${LIMIT:-500}" ${RUN:-} "$T/bin/hand" --headless --last-resort > "$log" 2>&1 < /dev/null
rc=$?
tc -s qdisc show dev wan0 | sed -n 2p
there tc -s qdisc show dev wan1 | sed -n 2p
if [ -n "${KEEP:-}" ]; then cp /tmp/hand-live-keep-*/keep.sock.log "$T/far-keep.log" 2>/dev/null; cp "$T"/run/hand/*.log "$T/" 2>/dev/null; fi
exit $rc
