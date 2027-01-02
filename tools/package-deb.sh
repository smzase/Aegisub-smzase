#!/usr/bin/env bash
# Run from the source root after configuring build/ with --prefix=/opt/aegisub-smzase.
set -euo pipefail

version=$1
output=$2
stage=$(mktemp -d)
trap 'rm -rf "$stage"' EXIT
root="$stage/opt/aegisub-smzase"
meson install -C build --no-rebuild --skip-subprojects --destdir "$stage"

# Leave the distribution's aegisub executable, translations and launcher alone.
mkdir -p "$stage/usr/bin" "$stage/usr/share/applications" "$stage/DEBIAN"
ln -s /opt/aegisub-smzase/bin/aegisub "$stage/usr/bin/aegisub-smzase"
sed -e 's/^Name=.*/Name=Aegisub smzase/' \
    -e 's/^Exec=aegisub /Exec=aegisub-smzase /' \
    -e 's/^TryExec=aegisub$/TryExec=aegisub-smzase/' \
    -e 's|^Icon=.*|Icon=/opt/aegisub-smzase/share/icons/hicolor/scalable/apps/org.aegisub.Aegisub.svg|' \
    "$root/share/applications/org.aegisub.Aegisub.desktop" > "$stage/usr/share/applications/aegisub-smzase.desktop"

# Ask dpkg for the actual runtime dependencies of both programs on this runner.
mkdir -p build/debian
printf 'Source: aegisub-smzase\n\nPackage: aegisub-smzase\nArchitecture: amd64\n' > build/debian/control
depends=$(cd build && dpkg-shlibdeps -O "$root/bin/aegisub" "$root/bin/aegisub-image-editor" | sed -n 's/^shlibs:Depends=//p')
test -n "$depends"
cat > "$stage/DEBIAN/control" <<EOF
Package: aegisub-smzase
Version: $version
Architecture: amd64
Maintainer: smzase <141757610+smzase@users.noreply.github.com>
Depends: $depends
Description: Aegisub smzase subtitle editor
EOF
dpkg-deb --root-owner-group --build "$stage" "$output"
dpkg-deb --info "$output"
apt-get --simulate install "./$output"
