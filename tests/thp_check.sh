#!/bin/sh
# thp_check.sh <thp-check> <hand> -- hold `hand keep` to THP (external/toe/docs/THP.md
# §12.3), as toe's checker would any host: over its stdio entry point. The keeper is a
# scratch one, in a runtime folder of its own, and is ended with it.
set -u
dir=$(mktemp -d) || exit 1
chmod 700 "$dir"
run() { XDG_RUNTIME_DIR="$dir" HOME="$dir" HAND_KEEP_DISK=0 "$@"; }
run "$1" -- "$2" keep --stdio
rc=$?
pid=$(run "$2" keep --status 2>/dev/null | sed -n 's/^keeper  pid \([0-9][0-9]*\).*/\1/p')
[ -n "$pid" ] && kill "$pid" 2>/dev/null
rm -rf "$dir"
exit $rc
