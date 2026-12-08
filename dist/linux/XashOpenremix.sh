#!/bin/sh
# Xash3D FWGS + OpenRemix launcher.
#
#   ./XashOpenremix.sh [valve|bshift|gearbox|cstrike] [engine options...]
#
# Half-Life's content is read from your Steam install, wherever its library is;
# set HL_DIR to the Half-Life folder to choose it yourself. If you copied the
# game folders next to this script instead, they are used as they are.

cd "$(dirname "$0")" || exit 1

GAME=valve
case "$1" in
	''|-*) ;;
	*) GAME=$1; shift ;;
esac

find_half_life()
{
	for steam in "$HOME/.local/share/Steam" "$HOME/.steam/steam" "$HOME/.var/app/com.valvesoftware.Steam/.local/share/Steam"; do
		vdf="$steam/steamapps/libraryfolders.vdf"
		libraries="$steam"
		if [ -f "$vdf" ]; then
			libraries="$libraries
$(sed -n 's/^[[:space:]]*"path"[[:space:]]*"\(.*\)"[[:space:]]*$/\1/p' "$vdf")"
		fi
		echo "$libraries" | while IFS= read -r library; do
			if [ -n "$library" ] && [ -f "$library/steamapps/common/Half-Life/valve/liblist.gam" ]; then
				echo "$library/steamapps/common/Half-Life"
				break
			fi
		done | head -n 1 | grep . && return 0
	done
	return 1
}

if [ -z "$HL_DIR" ] && [ ! -f "valve/liblist.gam" ]; then
	HL_DIR=$(find_half_life)
	if [ -z "$HL_DIR" ]; then
		echo "Half-Life not found in your Steam libraries." >&2
		echo "Set HL_DIR to its folder, e.g. HL_DIR=\"/path/to/steamapps/common/Half-Life\" $0" >&2
		exit 1
	fi
fi

export LD_LIBRARY_PATH="$PWD${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export REMIX_PATH="$PWD/libremix.so"
if [ -n "$HL_DIR" ]; then
	exec ./xash3d -ref openremix -rodir "$HL_DIR" -game "$GAME" "$@"
fi
exec ./xash3d -ref openremix -game "$GAME" "$@"
