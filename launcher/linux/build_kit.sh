#!/bin/bash
# Builds the MNR Linux build kit's libraries inside ubuntu:22.04 (glibc 2.35, so they run on any newer distro):
# SDL3, shaderc (with glslang and SPIRV-Tools) and the Vulkan loader, plus the Vulkan headers. Output:
# out/mnr-linux-kit-N.tar.xz, the release download the launcher's Setup fetches (LinuxBuildKit.cs: KitUrl, KitSha256);
# the compiler itself is Zig, which the launcher downloads from ziglang.org.
#   mkdir -p ~/buildkit && cp build_kit.sh ~/buildkit/ && docker run --rm -v ~/buildkit:/w ubuntu:22.04 bash /w/build_kit.sh
# ARM64 on an x86 PC through QEMU user emulation (apt install qemu-user-static binfmt-support; slow: hours):
#   docker run --rm --platform linux/arm64 -e KIT=mnr-linux-kit-arm64-1 -v ~/buildkit-arm64:/w ubuntu:22.04 bash /w/build_kit.sh
set -euo pipefail
SDL_VER=3.4.22
SHADERC_VER=v2026.5
VK_VER=v1.4.371
export DEBIAN_FRONTEND=noninteractive
apt-get update -qq
apt-get install -y -qq --no-install-recommends ca-certificates git curl xz-utils python3 build-essential pkg-config ninja-build \
    libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev libxfixes-dev libxtst-dev libxkbcommon-dev \
    libwayland-dev wayland-protocols libdecor-0-dev libegl1-mesa-dev libgles2-mesa-dev libdrm-dev libgbm-dev \
    libasound2-dev libpulse-dev libudev-dev libdbus-1-dev libibus-1.0-dev > /dev/null
apt-get install -y -qq --no-install-recommends cmake > /dev/null
cmake --version | head -1

KIT=${KIT:-mnr-linux-kit-1}   # ARM64 (handhelds, experimental): KIT=mnr-linux-kit-arm64-1, run with docker --platform linux/arm64 (see above)
K=/w/out/$KIT; rm -rf /w/out; mkdir -p $K/include $K/lib $K/licenses /w/src
cd /w/src

echo "== Vulkan headers + loader $VK_VER"
[ -d Vulkan-Headers ] || git clone -q --depth 1 -b $VK_VER https://github.com/KhronosGroup/Vulkan-Headers.git
[ -d Vulkan-Loader ] || git clone -q --depth 1 -b $VK_VER https://github.com/KhronosGroup/Vulkan-Loader.git
cmake -S Vulkan-Headers -B b-vkh -G Ninja -DCMAKE_INSTALL_PREFIX=/w/src/vkh > /dev/null && cmake --install b-vkh > /dev/null
cmake -S Vulkan-Loader -B b-vkl -G Ninja -DCMAKE_BUILD_TYPE=Release -DVULKAN_HEADERS_INSTALL_DIR=/w/src/vkh -DBUILD_TESTS=OFF \
      -DCMAKE_INSTALL_PREFIX=/w/src/vkl > /dev/null && cmake --build b-vkl > /dev/null && cmake --install b-vkl > /dev/null
cp -r vkh/include/vulkan vkh/include/vk_video $K/include/
cp -P vkl/lib/libvulkan.so* $K/lib/            # for linking; the system's own libvulkan.so.1 is used at run time
cp Vulkan-Headers/LICENSE.md $K/licenses/Vulkan-Headers.txt; cp Vulkan-Loader/LICENSE.txt $K/licenses/Vulkan-Loader.txt

echo "== SDL $SDL_VER"
[ -d SDL ] || git clone -q --depth 1 -b release-$SDL_VER https://github.com/libsdl-org/SDL.git
cmake -S SDL -B b-sdl -G Ninja -DCMAKE_BUILD_TYPE=Release -DSDL_SHARED=ON -DSDL_STATIC=OFF -DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF \
      -DSDL_WAYLAND_LIBDECOR=ON -DSDL_DISABLE_INSTALL_DOCS=ON -DCMAKE_INSTALL_PREFIX=/w/src/sdl > /dev/null
cmake --build b-sdl > /dev/null && cmake --install b-sdl > /dev/null
cp -r sdl/include/SDL3 $K/include/
cp -P sdl/lib/libSDL3.so* $K/lib/
cp SDL/LICENSE.txt $K/licenses/SDL3.txt

echo "== shaderc $SHADERC_VER"
[ -d shaderc ] || git clone -q --depth 1 -b $SHADERC_VER https://github.com/google/shaderc.git
(cd shaderc && python3 utils/git-sync-deps > /dev/null)
cmake -S shaderc -B b-shaderc -G Ninja -DCMAKE_BUILD_TYPE=Release -DSHADERC_SKIP_TESTS=ON -DSHADERC_SKIP_EXAMPLES=ON \
      -DSHADERC_SKIP_COPYRIGHT_CHECK=ON -DSPIRV_SKIP_TESTS=ON -DSPIRV_SKIP_EXECUTABLES=ON -DENABLE_GLSLANG_BINARIES=OFF \
      -DCMAKE_INSTALL_PREFIX=/w/src/shc > /dev/null
cmake --build b-shaderc --target shaderc_shared > /dev/null
mkdir -p $K/include/shaderc && cp shaderc/libshaderc/include/shaderc/*.h $K/include/shaderc/
cp -P b-shaderc/libshaderc/libshaderc_shared.so* $K/lib/
cp shaderc/LICENSE $K/licenses/shaderc.txt
cp shaderc/third_party/glslang/LICENSE.txt $K/licenses/glslang.txt
cp shaderc/third_party/spirv-tools/LICENSE $K/licenses/SPIRV-Tools.txt
cp shaderc/third_party/spirv-headers/LICENSE $K/licenses/SPIRV-Headers.txt

strip --strip-unneeded $K/lib/*.so.* 2>/dev/null || true
chmod 755 $K/lib/*.so.*
cat > $K/VERSIONS.txt <<EOF
SDL $SDL_VER
shaderc $SHADERC_VER (with its pinned glslang, SPIRV-Tools, SPIRV-Headers)
Vulkan-Headers / Vulkan-Loader $VK_VER
built on ubuntu:22.04 (glibc 2.35)
EOF
echo "== glibc symbols needed"
for f in $K/lib/*.so.*; do [ -L "$f" ] && continue; echo "$(basename $f): $(objdump -T $f | grep -o 'GLIBC_[0-9.]*' | sort -V | tail -1)"; done
ls -la $K/lib; du -sh $K
tar --owner=0 --group=0 -C /w/out -cJf /w/out/$KIT.tar.xz $KIT
sha256sum /w/out/$KIT.tar.xz; ls -la /w/out/$KIT.tar.xz
chown -R $(stat -c %u:%g /w) /w/out
