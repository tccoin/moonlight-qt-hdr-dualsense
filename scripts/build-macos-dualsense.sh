#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
root=$PWD
common=moonlight-common-c/moonlight-common-c
base=bf0fe07b3df9b1250c9627bbebe18c30c7b5118b
modules=$(git submodule status --recursive)
changes=$(git status --porcelain --ignore-submodules=none -- "$common" app/SDL_GameControllerDB qmdnsengine/qmdnsengine)
if [[ $(git rev-parse "HEAD:$common") != "$base" || $(git -C "$common" rev-parse HEAD) != "$base" || -n "$changes" ]] ||
   grep -qv '^ ' <<< "$modules"; then
    echo "Expected clean, initialized submodules at the pinned revisions." >&2
    exit 1
fi
build=$(mktemp -d "${TMPDIR:-/tmp}/moonlight.XXXXXXXX")
echo "Build directory: $build"
git ls-files -z --recurse-submodules | tar -cf - --null -T - | tar -xf - -C "$build"
cp app/streaming/input/dualsensehapticaudio.{cpp,h} "$build/app/streaming/input/"
(
    cd "$build/$common"
    git apply --check "$root/patches/dualsense.patch"
    git apply "$root/patches/dualsense.patch"
)
cd "$build"
if [[ -d "$root/libs/mac" ]]; then
    mkdir -p libs
    cp -R "$root/libs/mac" libs/
else
    python3 setup-deps.py
fi
qmake moonlight-qt.pro CONFIG+=release
make -j"${JOBS:-4}"
echo "Built $build/app/Moonlight.app"
