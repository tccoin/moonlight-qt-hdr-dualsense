# macOS HDR and DualSense client

This tree uses Moonlight Qt 032529d782242e3833e0b3b147dbbf96e878e3ca with its existing HDR pipeline. The official moonlight-stream/moonlight-common-c gitlink stays at 62e066388f1a1b133e0bee947b9a374311a3354b. The control extension lives in `patches/dualsense.patch`. No Wolf checkout, server, credentials or controller are needed to compile.

## Build from this client tree

Use full Xcode with the macOS SDK, Git, Python 3, make and Qt 6 with qmake, Qt Declarative, SVG and Tools on PATH. Tested configuration uses Apple Silicon and Qt 6.11.2. Select Xcode via DEVELOPER_DIR if needed.

```sh
git submodule update --init --recursive
JOBS=8 ./scripts/build-macos-dualsense.sh
```

Run the first command on a fresh checkout. Preserve local submodule work before updating an existing checkout. The script rejects changed or missing submodules. It copies tracked sources and the two receiver files into a fresh temporary directory, checks and applies the patch there once, then builds a release app. Each run prints its own build directory. Keep it for inspection or remove that specific directory after use. The source checkout stays unpatched. Re-run the script after source edits. It uses a trusted local `libs/mac` cache if present or downloads upstream v17 dependencies using setup-deps.py in the disposable copy. The output is a development build requiring local libraries. Deployment, signing for distribution and installation are separate.

## Verify

Run `git submodule status --recursive` before and after the build. All entries should start with a space and retain their hashes. In the printed build directory run `file app/Moonlight.app/Contents/MacOS/Moonlight` and inspect `moonlight-common-c/moonlight-common-c/src/ControlStream.c` for 0x5504.

The negotiated encrypted control extension accepts v1 controller 0 stereo signed 8-bit PCM at 3000 Hz in 32-frame packets. For a hardware check, use a Bluetooth DualSense and a compatible sender. Check the client log for non-silent sequence numbers, peak levels and a successful first HID report 0x32. Confirm left, silence and right physically. Synthetic output alone cannot verify game audio capture. HDR requires a separate display and stream check.
