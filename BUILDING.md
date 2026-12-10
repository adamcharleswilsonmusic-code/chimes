# Building Chimes

The following steps build Chimes 1.4.12 for the M‑VAVE FM‑1. Run the commands from the project root. The build and tests run on your computer. You can leave the instrument disconnected.

## Build tools

Use Python 3.8 or later, Git, curl, tar with xz support, and a POSIX shell. The vendor compiler runs natively on x86‑64 Linux. On macOS and ARM Linux, start Docker with support for `linux/amd64` containers. Have a host C11 compiler such as Clang or GCC available for the tests.

```sh
sh tools/get_toolchain.sh "$HOME/.jieli"
git clone --depth 1 --branch AC79NN_SDK_V1.2.1_2023-12-13 \
  https://gitee.com/Jieli-Tech/fw-AC79_AIoT_SDK.git "$HOME/fw-AC79_AIoT_SDK"
export JIELI_TOOLCHAIN="$HOME/.jieli/toolchain"
export AC79_SDK="$HOME/fw-AC79_AIoT_SDK"
```

The reference SDK commit is `d179b4484759423312073f5fbb232501aa491047`. You can check it with `git -C "$AC79_SDK" rev-parse HEAD`. The packager verifies the three SDK binary inputs against their recorded SHA‑256 hashes.

The vendor download URL can change what it serves. The reference toolchain is `jieli-linux-toolchains-20260730.1`, with JieLi clang 4.0.1. Check the compiler before comparing builds. The expected SHA‑256 is `c45189ee624de0430deb0db02e6dce171fb5538e7fe323e3964dc8ac6236240f`.

```sh
python3 -c 'import hashlib, os, pathlib; print(hashlib.sha256((pathlib.Path(os.environ["JIELI_TOOLCHAIN"]) / "pi32v2/bin/clang").read_bytes()).hexdigest())'
```

If that differs, point `JIELI_TOOLCHAIN` at an installation of the stated toolchain version. On hosts that use Docker, the build selects `debian:bookworm-slim@sha256:7c7b2c966bc9ee8cedfeef67e0e279108992c77681fa595db4a9d65c06ccc587`. The first run may need to download that image. The compiler container runs with networking disabled.

## Build and verify the release

```sh
unset X0X_FONTSET X0X_FONT_DIRS OM_CDC JIELI_DOCKER_IMAGE
sh build.sh
python3 -c 'import hashlib, pathlib; p=pathlib.Path("build/chimes-1.4.12.fwsc"); print(hashlib.sha256(p.read_bytes()).hexdigest())'
```

The installable package is `build/chimes-1.4.12.fwsc`. The build also produces the application in `build/omni.bin` and the update loader in `build/loader/ota.bin`. To build with a different product version, pass `--release X.Y.Z` to `sh build.sh`. Its package identity and checksum will change.

## Run the tests

```sh
sh tests/run.sh
```

The host suites cover the original voice references, wind-chime strikes and tuning, effects, noise, the physical controls and saved settings, the 3D display, and both stages of the simulated USB update. The seven numbered WAVs in `previews/Sound Auditions` are fixtures for the voice comparison, including the unselected thumb piano. The tests create temporary executables and exercise simulated device storage.

You can also test a downloaded package directly. With one package, the loader starts with three altered application sectors and checks that it restores all three. To exercise migration from a particular earlier release, pass both packages in this order.

```sh
sh tests/run.sh /path/to/current.fwsc
sh tests/run.sh /path/to/current.fwsc /path/to/previous.fwsc
```

After installing, `python tools/check_playback.py` reports the six pitches currently loaded on the FM-1 and measures its audio blocks and animation for six seconds. Add `--test-notes` to play six MIDI strikes and read both stereo channels before and after the physical Master knob. This check keeps the current preset and volume setting.

## Artwork and optional regeneration

The build reads the released Barlow glyph data from `assets/fonts/felucca_font.h`. This keeps the firmware identical across systems with different font libraries. The original font files and their licenses are in the same directory. For typography changes, regenerate a header with the included fonts.

```sh
python3 -m venv .venv
. .venv/bin/activate
python -m pip install -r requirements-build.txt
python tools/gen_font.py /tmp/chimes-font.h
cmp /tmp/chimes-font.h assets/fonts/felucca_font.h
```

The release font was generated with Pillow 11.3.0, FreeType 2.13.3 and no libraqm. Its header SHA‑256 is `a1895b7567893896b22f9da13287f6ed17798eccd568dc8bce5423949134486f`. Selecting another font set through `X0X_FONTSET` runs the generator during the build.

The live wind-chime geometry is built in the scene renderer. The two-minute orbit preview uses the FM-1’s renderer and audio engine together. It requires a host C compiler and FFmpeg. The command-line hardware installer uses `mido` and `python-rtmidi`.
