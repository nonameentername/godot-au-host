GODOT ?= godot

all: osxcross

godot-install:
	$(GODOT) --headless -s package.gd install

dev-build:
	cmake -S . -B build/dev -DCMAKE_BUILD_TYPE=Debug
	cmake --build build/dev -j
	mkdir -p addons/audio-plugin-host/bin/macos/backends
	cp -f build/dev/backends/libaudio_plugin_host_au.dylib addons/audio-plugin-host/bin/macos/backends/

test-cli: dev-build
	CLI="$$(find build/dev/vcpkg_installed -path '*/tools/audio-plugin-host/audio-plugin-host' -type f | head -n 1)"; \
	"$$CLI" --backends-dir ./build/dev/backends \
		--search-path au=./build/dev/tests \
		--list | grep 'au://aumu/smpl/nnen'; \
	"$$CLI" --backends-dir ./build/dev/backends \
		--search-path au=./build/dev/tests \
		--info --param gain=0.5 --out build/dev/test_au.wav \
		"au://aumu/smpl/nnen"

test-godot: dev-build
	AU_PATH="$$(realpath build/dev/tests)" \
		$(GODOT) --headless --audio-driver Dummy -s auhost_run_scene.gd --quit-after 300

format:
	clang-format -i src/*.cpp src/*.h tests/simple_plugin/*.cpp
	@if command -v gdformat >/dev/null 2>&1; then \
		gdformat main.gd package.gd auhost_run_scene.gd; \
	fi

SHELL_COMMAND = bash

docker-osxcross:
	docker build -t godot-auhost-osxcross ./platform/osxcross

shell-osxcross: docker-osxcross
	docker run -it --rm -v ${CURDIR}:${CURDIR} -w ${CURDIR} godot-auhost-osxcross ${SHELL_COMMAND}

osxcross: osxcross-debug osxcross-release

osxcross-debug:
	$(MAKE) shell-osxcross SHELL_COMMAND='./platform/osxcross/build_debug.sh'

osxcross-release:
	$(MAKE) shell-osxcross SHELL_COMMAND='./platform/osxcross/build_release.sh'

clean:
	rm -rf build addons/audio-plugin-host vcpkg_installed

.PHONY: all godot-install dev-build test-cli test-godot format docker-osxcross shell-osxcross osxcross osxcross-debug osxcross-release clean
