#!/usr/bin/env bash
# Builds the 64-bit game code the release ships and installs it into OUTPUT as
# <game>/cl_dlls and <game>/dlls:
#   hlsdk-portable master (valve), bshift (bshift) and opfor (gearbox),
#   CS16Client with ReGameDLL_CS and YaPB (cstrike).
#
# usage: build-games.sh SOURCES OUTPUT
#   SOURCES holds the checkouts hlsdk-master, hlsdk-bshift, hlsdk-opfor and
#   cs16-client (with submodules). On Windows, run it from Git Bash inside an
#   x64 MSVC developer environment.
set -euo pipefail

if [[ $# -ne 2 ]]; then
	echo "usage: $0 SOURCES OUTPUT" >&2
	exit 2
fi

sources=$(cd "$1" && pwd)
mkdir -p "$2"
output=$(cd "$2" && pwd)

case "$(uname -s)" in
	MINGW*|MSYS*|CYGWIN*) windows=1 ;;
	*) windows=0 ;;
esac

python=python3
command -v "$python" >/dev/null 2>&1 || python=python

for branch in master bshift opfor; do
	echo "::group::hlsdk-portable $branch"
	cd "$sources/hlsdk-$branch"
	"$python" waf configure -T release -8
	"$python" waf build
	"$python" waf install --destdir="$output"
	echo "::endgroup::"
done

echo "::group::CS16Client"
cd "$sources/cs16-client"
if [[ $windows == 1 ]]; then
	cmake --preset win32-release-amd64
else
	# stb_truetype keeps the menu from needing FreeType
	cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DMAINUI_USE_STB=ON
fi
cmake --build build
cmake --install build --prefix "$output"
echo "::endgroup::"

# Debug symbols travel separately
find "$output" \( -name '*.pdb' -o -name '*.lib' -o -name '*.exp' \) -print0 | while IFS= read -r -d '' file; do
	if [[ $file == *.pdb ]]; then
		mkdir -p "$output/../game-symbols/$(dirname "${file#"$output"/}")"
		mv "$file" "$output/../game-symbols/${file#"$output"/}"
	else
		rm -f "$file"
	fi
done

echo "Game code:"
find "$output" -type f | sed "s|^$output/|  |" | sort
