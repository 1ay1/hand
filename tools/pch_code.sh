#!/bin/sh
# tools/pch_code.sh — the PCH's code, compiled on every core.
#
# hand.pch carries all of mayag's code. As one module that is ~190 s of
# compiling on ONE core, which the link waits for, and ccache can't keep it.
# Here the module is split, the parts are optimised at once, and inlining
# still reaches across them (ThinLTO). The last few results are kept by what
# went in: a header touched, or changed and changed back, costs nothing.
#
#   pch_code.sh <hand.pch> <out.o> <llvm-split> <ld.lld> <parts> <inline limit> <compiler and flags...>
#
# inline limit: the largest function inlined across parts (LLVM's default is
# 100). 10 halves the work, but hand then runs 25-57% slower: not for release.
set -eu
pch=$1 out=$2 split=$3 lld=$4 parts=$5 limit=$6
shift 6
dir=$out.parts dis=${split%split}dis kept=$out.kept
mkdir -p "$kept"
key=$({ cat "$pch" "$0"; echo "$parts" "$limit" "$@"; "$1" --version; } | sha256sum | cut -c1-32)
if [ -f "$kept/$key.o" ]; then
    touch "$kept/$key.o"
    cp -f "$kept/$key.o" "$out"
    exit 0
fi
rm -rf "$dir"
mkdir -p "$dir"
"$@" -Xclang -disable-llvm-passes -emit-llvm -c "$pch" -o "$dir/raw.bc"
"$split" -j"$parts" "$dir/raw.bc" -o "$dir/part"
# A linkonce function goes when its own module does not use it; here its user
# may be in another part. As weak it stays (the link drops the spare ones). So
# too a library inline the module only borrowed (available_externally).
part() {
    n=$1; shift
    "$dis" "$dir/part$n" -o - | sed -E 's/^(define |@.* = )linkonce/\1weak/; s/^define available_externally /define weak_odr /' > "$dir/part$n.ll"
    "$@" -flto=thin -Wno-unused-command-line-argument -c -x ir "$dir/part$n.ll" -o "$dir/part$n.o"
}
i=0 pids=
while [ "$i" -lt "$parts" ]; do
    part "$i" "$@" &
    pids="$pids $!" i=$((i + 1))
done
for p in $pids; do wait "$p"; done
"$lld" -r --thinlto-jobs="$parts" -mllvm -import-instr-limit="$limit" "$dir"/part*.o -o "$out"
rm -rf "$dir"
cp -f "$out" "$kept/$key.tmp" && mv -f "$kept/$key.tmp" "$kept/$key.o"
ls -t "$kept"/*.o | tail -n +5 | while read -r old; do rm -f "$old"; done
