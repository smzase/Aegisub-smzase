#!/bin/sh
# Check the numeric base version against metainfo. Release tags may name
# that version or a weekly smzase build.
#
# Usage: tools/check-release-version.sh [vX.Y.Z | v27w01a]
set -eu

srcdir=$(cd "$(dirname "$0")/.." && pwd)
metainfo="$srcdir/packages/desktop/aegisub.metainfo.xml.in.in"

version=$(sed -n "s/^ *version: '\([^']*\)'.*/\1/p" "$srcdir/meson.build" | head -n 1)
if [ -z "$version" ]; then
  echo "Could not read the project version from meson.build" >&2
  exit 1
fi

status=0

latest=$(sed -n 's/^ *<release version="\([^"]*\)".*/\1/p' "$metainfo" | head -n 1)
if [ "$latest" != "$version" ]; then
  echo "meson.build is at $version, but the newest release in $(basename "$metainfo") is ${latest:-missing}" >&2
  status=1
fi

if [ $# -gt 0 ] && [ "$1" != "v$version" ] && ! printf '%s\n' "$1" | grep -Eq '^v[0-9]{2}w(0[1-9]|[1-4][0-9]|5[0-4])[a-z]+$'; then
  echo "Tag $1 does not match the meson.build version $version" >&2
  status=1
fi

if [ $status -eq 0 ]; then
  echo "Release version $version is consistent"
fi
exit $status
