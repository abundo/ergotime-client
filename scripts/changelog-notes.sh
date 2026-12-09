#!/bin/sh
# Print the CHANGELOG.md section for one version. The tag workflow uses
# this text as the GitHub release body.
# Usage: changelog-notes.sh v1.2.1 [CHANGELOG.md]
set -eu
if [ "$#" -lt 1 ] || [ "$#" -gt 2 ]; then
  echo "usage: changelog-notes.sh VERSION [CHANGELOG.md]" >&2
  exit 1
fi
version=${1#v}
file=${2:-CHANGELOG.md}
case "$version" in
  *[!0-9.]*)
    echo "changelog-notes.sh: version must look like 1.2.1 (got $1)" >&2
    exit 1
    ;;
esac
if [ ! -f "$file" ]; then
  echo "changelog-notes.sh: $file not found" >&2
  exit 1
fi
notes=$(awk -v ver="$version" '
  $0 ~ "^## \\[" ver "\\]( |$)" { found = 1; next }
  found && /^## \[/ { exit }
  found { print }
' "$file")
notes=$(printf '%s\n' "$notes" | sed -e '/./,$!d' | sed -e :a -e '/^\n*$/{$d;N;ba' -e '}')
if [ -z "$notes" ]; then
  echo "changelog-notes.sh: no section for [$version] in $file" >&2
  exit 1
fi
printf '%s\n' "$notes"
