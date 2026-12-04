#!/bin/sh
# Compares shared/ with the Arqulators files it copies (the submodule, or the checkout given), so a
# changed copy or an Arqulators update that missed one shows up.
root=$(cd "$(dirname "$0")/.." && pwd)
from=${1:-$root/arqulators}
status=0
while read -r copy original; do
	if ! cmp -s "$root/shared/$copy" "$from/$original"; then
		echo "differs: shared/$copy from $original"
		status=1
	fi
done <<EOF
libretro/libretro.h libretro/libretro.h
libretro/link.T libretro/link.T
libretro/options.c libretro/options.c
libretro/options.h libretro/options.h
EOF
[ $status = 0 ] && echo "shared/ matches $(git -C "$from" log -1 --format=%h 2>/dev/null || echo "$from")"
exit $status
