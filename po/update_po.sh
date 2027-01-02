#!/bin/sh
set -e

# Use as './update_po.sh de ja' to only update some po files,
# or as `./update_po.sh` to update all of them.

for lang in ${@:-$(cat LINGUAS)} ; do
  # If using gettext < 0.21, run twice to avoid reversing order of old strings
  # ref: https://savannah.gnu.org/bugs/?58778
  msgmerge --update --backup=none --previous "$lang".po aegisub.pot
  if [ -f image-editor/aegisub-image-editor.pot ] && [ -f "image-editor/$lang.po" ]; then
    msgmerge --update --backup=none --previous "image-editor/$lang.po" image-editor/aegisub-image-editor.pot
  fi
done
