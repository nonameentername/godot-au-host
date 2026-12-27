godot-au-host
=============

[![builds](https://github.com/nonameentername/godot-au-host/actions/workflows/builds.yml/badge.svg)](https://github.com/nonameentername/godot-au-host/actions/workflows/builds.yml)
[![docker_builds](https://github.com/nonameentername/godot-au-host/actions/workflows/build_images.yml/badge.svg)](https://github.com/nonameentername/godot-au-host/actions/workflows/build_images.yml)

macOS Audio Unit (AU) plugin backend for [godot-audio-plugin-host](https://github.com/nonameentername/godot-audio-plugin-host).

This repository builds the dynamic `audio_plugin_host_au` backend library loaded at runtime on macOS by `godot-audio-plugin-host` (both inside Godot and from the standalone `audio-plugin-host` CLI).

Plugin URI Format
-----------------

Audio Units are addressed by their 4-character `AudioComponentDescription` codes (`type`/`subtype`/`manufacturer`, percent-encoded for spaces or special characters):

- `au://aumu/dls%20/appl` — Apple DLSMusicDevice
- `au://aufx/lpas/appl` — Apple AULowpass
- `au://aufx/dely/appl` — Apple AUDelay

How to Install
--------------

Install alongside `godot-audio-plugin-host` using `godot-package` or by extracting the release archives into your Godot project:

```gdscript
extends "res://addons/godot-package/package.gd"

func _requirements():
	dependency("nonameentername/godot-audio-plugin-host", {"tag": "v0.1.0-beta.1"})
	dependency("nonameentername/godot-au-host", {"tag": "v0.1.0-beta.1"})
```

How to Build
------------

### Local Development Build (macOS)

1. Initialize git submodules and bootstrap `vcpkg`:

```bash
git submodule update --init --recursive
./modules/vcpkg/bootstrap-vcpkg.sh -disableMetrics
```

2. Build the backend shared library (`vcpkg` automatically installs `audio-plugin-host`):

```bash
make dev-build
```

3. *(Optional)* Run the standalone CLI test or install `godot-audio-plugin-host` via `godot-package` to open/run the project in Godot 4.8:

```bash
# Test via standalone audio-plugin-host CLI:
make test-cli

# Download addons/audio-plugin-host/ via godot-package and run in Godot 4.8:
godot --headless -s package.gd install
make test-godot
```

### Cross-Compile for macOS (Docker + osxcross)

```bash
make osxcross
```
