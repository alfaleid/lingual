#!/bin/bash
# build.sh BLOOD_CHECKOUT: cross-builds both programs into dist/.
# BLOOD_CHECKOUT is a clone of github.com/anomalyco/blood at tag v0.0.25; MINGW_HEADERS as cc.sh explains.
set -e
chmod +x "$(dirname "$0")/cc.sh"
here=$(dirname "$(readlink -f "$0")"); src=$(readlink -f "$here/../.."); w=$(mktemp -d)
clang-19 --target=x86_64-w64-windows-gnu -c "$here/shim.S" -o "$here/shim.o"
clang-19 --target=x86_64-w64-windows-gnu -O2 -c "$here/shim_c.c" -o "$here/shim_c.o"
cp -r "$src/core" "$src/app" "$src/gui" "$w/"; cp -rL "$1/pkg" "$w/pkg"
# MinGW's headers contain inline assembly, which Blood refuses in downloaded packages, so its ui package is built as our own.
sed -i 's/, source: \.Blood//; s/, allow_callbacks: \[[^]]*\]//' "$w"/{core,app,gui}/package.blood
echo 'Workspace { members: ["core", "app", "gui", "pkg/abi", "pkg/color", "pkg/gpu", "pkg/motion", "pkg/toml", "pkg/ui", "pkg/ui/app", "pkg/ui/authority", "pkg/ui/doc", "pkg/ui/handoff", "pkg/ui/render_plan", "pkg/ui/tokens"] }' > "$w/workspace.blood"
export BLOOD_CC="$here/cc.sh" INCLUDE=/usr/share/mingw-w64/include
mkdir -p "$src/dist"; cd "$w"
blood build app.main --target x86_64-pc-windows-msvc -o "$src/dist/Lingual.exe"
blood build gui.main --target x86_64-pc-windows-msvc -o "$src/dist/LingualWindow.exe"
