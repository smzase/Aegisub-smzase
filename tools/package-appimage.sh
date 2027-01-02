#!/usr/bin/env bash
# Use the same native binaries and resources as the Debian package.
set -euo pipefail

output=$(realpath "$1")
arch=$(uname -m)
case "$arch" in
    x86_64)
        deploy_sha=c20cd71e3a4e3b80c3483cef793cda3f4e990aca14014d23c544ca3ce1270b4d
        runtime_sha=2fca8b443c92510f1483a883f60061ad09b46b978b2631c807cd873a47ec260d
        ;;
    aarch64)
        deploy_sha=620095110d693282b8ebeb244a95b5e911cf8f65f76c88b4b47d16ae6346fcff
        runtime_sha=00cbdfcf917cc6c0ff6d3347d59e0ca1f7f45a6df1a428a0d6d8a78664d87444
        ;;
    *) echo "Unsupported architecture: $arch" >&2; exit 1 ;;
esac

stage="$PWD/build/stage/opt/aegisub-smzase"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
curl -fLsS --retry 3 -o linuxdeploy "https://github.com/linuxdeploy/linuxdeploy/releases/download/1-alpha-20251107-1/linuxdeploy-$arch.AppImage"
curl -fLsS --retry 3 -o runtime "https://github.com/AppImage/type2-runtime/releases/download/20251108/runtime-$arch"
printf '%s  linuxdeploy\n%s  runtime\n' "$deploy_sha" "$runtime_sha" | sha256sum -c -
chmod +x linuxdeploy runtime

mkdir AppDir
cp -a "$stage" AppDir/usr
ln -s ../locale AppDir/usr/share/aegisub/locale
desktop=AppDir/usr/share/applications/org.aegisub.Aegisub.desktop
sed -i 's/^Name=.*/Name=Aegisub smzase/' "$desktop"
desktop-file-validate "$desktop"
cat > AppDir/AppRun <<'EOF'
#!/bin/sh
set -eu
export APPDIR="$(dirname "$(readlink -f "$0")")"
export LD_LIBRARY_PATH="$APPDIR/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export XDG_DATA_DIRS="$APPDIR/usr/share:${XDG_DATA_DIRS:-/usr/local/share:/usr/share}"
exec "$APPDIR/usr/bin/aegisub" "$@"
EOF
chmod +x AppDir/AppRun
# Extract-and-run works on hosted runners without a FUSE device. Both programs
# must be scanned: the standalone image editor has its own dependencies.
NO_STRIP=1 ./linuxdeploy --appimage-extract-and-run --appdir AppDir
test -f AppDir/usr/share/aegisub/locale/zh_CN/LC_MESSAGES/aegisub.mo
test -f AppDir/usr/share/aegisub/automation/include/aegisub/clipboard.lua
test -f AppDir/org.aegisub.Aegisub.desktop
test -f AppDir/.DirIcon

# A type-2 AppImage is the native executable runtime followed by SquashFS.
mksquashfs AppDir payload.squashfs -noappend -all-root -no-progress -comp zstd
cat runtime payload.squashfs > "$output"
chmod +x "$output"
"$output" --appimage-extract > /dev/null
for exe in aegisub aegisub-image-editor; do
    LD_LIBRARY_PATH="$PWD/squashfs-root/usr/lib" ldd "squashfs-root/usr/bin/$exe" > "$exe.libs"
    if grep 'not found' "$exe.libs"; then exit 1; fi
done

# Start the actual image with an isolated profile and wait for the main window.
export HOME="$work/home" AEGISUB_CONFIG="$work/test.json"
mkdir -p "$HOME"
echo '{"App":{"First Start":false,"Language":"en_US"}}' > "$AEGISUB_CONFIG"
xvfb-run -a bash -eu -c '
    "$1" --appimage-extract-and-run &
    pid=$!
    trap "kill $pid 2>/dev/null || true" EXIT
    timeout 60 xdotool search --sync --onlyvisible --name "Aegisub smzase"
' bash "$output"
