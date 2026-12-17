#!/usr/bin/env bash
# tools/package.sh OS ARCH BUILD OUT -- hand's release files for one platform.
#
#   macos   ARCH=arm64|x86_64   hand.app (its non-system dylibs inside), in a .dmg and a .zip
#   linux   ARCH=x86_64|aarch64 a .tar.gz, and .deb / .rpm / Arch packages (nfpm, if installed)
#   windows ARCH=x64|arm64      a .zip with hand.exe (one file: ConPTY rides inside), and a
#                               per-user installer, no administrator (Inno Setup, if installed)
#
# VERSION comes from the environment, else CMakeLists.txt's project().
# .github/workflows/release.yml runs it on each platform's runner.
set -euo pipefail
os=$1 arch=$2 build=$3 out=$4
root=$(cd "$(dirname "$0")/.." && pwd)
version=${VERSION:-$(sed -nE 's/^project\(hand VERSION ([0-9.]+).*/\1/p' "$root/CMakeLists.txt")}
name="hand-$version-$os-$arch"
mkdir -p "$out"
out=$(cd "$out" && pwd)
stage=$(mktemp -d)

case "$os" in
macos)
    app="$stage/hand.app"
    mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources" "$app/Contents/Frameworks"
    cp "$build/hand" "$app/Contents/MacOS/hand"
    cp "$root/res/macos/hand.icns" "$app/Contents/Resources/hand.icns"
    minos=$(vtool -show-build "$build/hand" | awk '/minos/ {print $2; exit}')
    sed -e "s/@VERSION@/$version/g" -e "s/@MINOS@/${minos:-11.0}/g" "$root/res/macos/Info.plist" > "$app/Contents/Info.plist"

    # every dylib not the system's (the toolchain's libc++, libc++abi,
    # libunwind: Homebrew's or conda-forge's) goes in Frameworks, and every
    # reference to it through @rpath
    fw="$app/Contents/Frameworks"
    rpaths=$(otool -l "$build/hand" | awk '/LC_RPATH/ {getline; getline; print $2}')   # where the linker was told to look
    resolve() {   # a load command's path -> the file on this machine
        case "$1" in
            @rpath/*)
                local n=${1#@rpath/} d
                for d in $rpaths /opt/homebrew/opt/llvm/lib/c++ /opt/homebrew/opt/llvm/lib/unwind /opt/homebrew/opt/llvm/lib \
                         /usr/local/opt/llvm/lib/c++ /usr/local/opt/llvm/lib/unwind /usr/local/opt/llvm/lib; do
                    [ -f "$d/$n" ] && { echo "$d/$n"; return; }
                done ;;
            *) echo "$1" ;;
        esac
    }
    bundle() {
        local f=$1 ref path n
        for ref in $(otool -L "$f" | awk 'NR > 1 {print $1}'); do
            case "$ref" in /usr/lib/*|/System/*|@executable_path/*|@loader_path/*) continue ;; esac
            path=$(resolve "$ref")
            [ -f "$path" ] || continue
            n=$(basename "$path")
            [ "$n" = "$(basename "$f")" ] && continue   # its own id
            if [ ! -f "$fw/$n" ]; then
                cp "$path" "$fw/$n"
                chmod u+w "$fw/$n"
                install_name_tool -id "@rpath/$n" "$fw/$n"
                bundle "$fw/$n"
            fi
            install_name_tool -change "$ref" "@rpath/$n" "$f"
        done
    }
    exe="$app/Contents/MacOS/hand"
    bundle "$exe"
    for r in $(otool -l "$exe" | awk '/LC_RPATH/ {getline; getline; print $2}'); do
        install_name_tool -delete_rpath "$r" "$exe"
    done
    install_name_tool -add_rpath "@executable_path/../Frameworks" "$exe"
    for l in "$fw"/*.dylib; do
        [ -f "$l" ] || continue
        install_name_tool -add_rpath "@loader_path" "$l" 2>/dev/null || true
    done
    rmdir "$fw" 2>/dev/null || true
    echo "hand.app links:"; otool -L "$exe" | sed 1d
    linked=("$exe")
    for l in "$fw"/*.dylib; do [ -f "$l" ] || continue; linked+=("$l"); done
    if otool -L "${linked[@]}" | awk '/^[[:space:]]/ {print $1}' | grep -vE '^(/usr/lib/|/System/|@rpath/|@executable_path/|@loader_path/)'; then
        echo "package: hand.app still loads a dylib from outside itself" >&2
        exit 1
    fi
    # Developer ID signed and notarized when the release has the credentials
    # (MACOS_SIGN_IDENTITY; NOTARY_KEY = an App Store Connect API key file,
    # NOTARY_KEY_ID, NOTARY_ISSUER), else ad-hoc: arm64 runs nothing
    # unsigned, and install_name_tool broke the linker's signature.
    ident=${MACOS_SIGN_IDENTITY:-}
    if [ -n "$ident" ]; then
        # inside out (--deep is not for signing): the bundled dylibs, then the
        # app; hardened runtime and a secure timestamp, as notarization requires
        for l in "$fw"/*.dylib; do
            [ -f "$l" ] || continue
            codesign --force --timestamp --options runtime --sign "$ident" "$l"
        done
        codesign --force --timestamp --options runtime --entitlements "$root/res/macos/hand.entitlements" \
                 --sign "$ident" "$app"
        codesign --verify --strict --verbose=2 "$app"
    else
        codesign --force --deep --sign - "$app"
    fi
    "$exe" --version

    notarize() {   # FILE (.zip/.dmg): Apple's verdict, its log when it is not "Accepted"
        [ -n "$ident" ] && [ -n "${NOTARY_KEY:-}" ] || return 0
        local res id status
        res=$(xcrun notarytool submit "$1" --key "$NOTARY_KEY" --key-id "$NOTARY_KEY_ID" --issuer "$NOTARY_ISSUER" \
                                       --wait --timeout 60m --output-format json)
        id=$(printf '%s' "$res" | plutil -extract id raw -o - -)
        status=$(printf '%s' "$res" | plutil -extract status raw -o - -)
        echo "notarization of $(basename "$1"): $status ($id)"
        if [ "$status" != "Accepted" ]; then
            xcrun notarytool log "$id" --key "$NOTARY_KEY" --key-id "$NOTARY_KEY_ID" --issuer "$NOTARY_ISSUER" || true
            exit 1
        fi
    }
    if [ -n "$ident" ] && [ -n "${NOTARY_KEY:-}" ]; then
        # the app's ticket is stapled to it, so it opens offline from the .zip too
        ditto -c -k --keepParent "$app" "$stage/notarize.zip"
        notarize "$stage/notarize.zip"
        rm "$stage/notarize.zip"
        xcrun stapler staple "$app"
    fi

    ditto -c -k --keepParent "$app" "$out/$name.zip"
    ln -s /Applications "$stage/Applications"
    hdiutil create -quiet -volname "hand $version" -srcfolder "$stage" -ov -format UDZO "$out/$name.dmg"
    if [ -n "$ident" ]; then
        codesign --force --timestamp --sign "$ident" "$out/$name.dmg"
        if [ -n "${NOTARY_KEY:-}" ]; then
            notarize "$out/$name.dmg"
            xcrun stapler staple "$out/$name.dmg"
        fi
    fi
    ;;

linux)
    d="$stage/$name"
    mkdir -p "$d"
    cp "$build/hand" "$d/hand"
    strip "$d/hand"
    cp "$root/res/linux/hand.desktop" "$root/res/linux/hand.png" "$root/LICENSE" "$root/README.md" "$d/"
    echo "hand links:"; ldd "$d/hand" || true
    if ldd "$d/hand" | grep -E 'libstdc\+\+|libgcc_s'; then
        echo "package: hand must carry its C++ runtime (-static-libstdc++ -static-libgcc)" >&2
        exit 1
    fi
    "$d/hand" --version
    tar -C "$stage" -czf "$out/$name.tar.gz" "$name"
    if command -v nfpm >/dev/null; then
        case "$arch" in x86_64) deb_arch=amd64 ;; aarch64) deb_arch=arm64 ;; *) deb_arch=$arch ;; esac
        # nfpm expands no variables in contents' paths: the spec is filled in here
        sed -e "s|\${VERSION}|$version|g" -e "s|\${ARCH}|$deb_arch|g" -e "s|\${BIN}|$d/hand|g" \
            "$root/res/linux/nfpm.yaml" > "$stage/nfpm.yaml"
        for p in deb rpm archlinux; do
            (cd "$root" && nfpm package -f "$stage/nfpm.yaml" -p "$p" -t "$out/")
        done
    fi
    ;;

windows)
    d="$stage/$name"
    mkdir -p "$d"
    cp "$build/hand.exe" "$d/hand.exe"
    cp "$root/LICENSE" "$root/README.md" "$d/"
    "$d/hand.exe" --version
    if command -v 7z >/dev/null; then
        (cd "$stage" && 7z a -tzip -bso0 "$out/$name.zip" "$name")
    else
        powershell -NoProfile -Command "Compress-Archive -Path '$(cygpath -w "$d")' -DestinationPath '$(cygpath -w "$out/$name.zip")' -Force"
    fi
    # the installer: per user, no administrator (res/windows/hand.iss, Inno Setup 6)
    iscc=$(command -v iscc || command -v ISCC || true)
    for p in "/c/Program Files (x86)/Inno Setup 6/ISCC.exe" "/c/Program Files/Inno Setup 6/ISCC.exe"; do
        [ -z "$iscc" ] && [ -f "$p" ] && iscc=$p
    done
    if [ -n "$iscc" ]; then
        # MSYS_NO_PATHCONV: Git Bash would turn /DVersion=... into a path
        MSYS_NO_PATHCONV=1 MSYS2_ARG_CONV_EXCL='*' "$iscc" /Q "/DVersion=$version" "/DArch=$arch" "/DSrc=$(cygpath -w "$d")" "/DOut=$(cygpath -w "$out")" "$(cygpath -w "$root/res/windows/hand.iss")"
    else
        echo "package: no Inno Setup (ISCC.exe): no installer" >&2
    fi
    ;;

*)
    echo "usage: package.sh macos|linux|windows ARCH BUILD_DIR OUT_DIR" >&2
    exit 2
    ;;
esac
rm -rf "$stage"
ls -l "$out"
