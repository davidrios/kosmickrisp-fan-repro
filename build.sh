#!/usr/bin/env bash
# Build kk-fan-repro (macOS) against the Vulkan SDK: its headers,
# loader and glslc. Output beside this script.
#   ./build.sh
#   VK_ICD_FILENAMES=<driver json> ./kk-fan-repro
# SPDX-License-Identifier: MIT
set -euo pipefail
D="$(cd "$(dirname "$0")" && pwd)"
SDK="${VULKAN_SDK:-$(ls -d "$HOME"/VulkanSDK/*/macOS 2>/dev/null | tail -1)}"
[ -d "$SDK/include/vulkan" ] || { echo "no Vulkan SDK (VULKAN_SDK=<sdk>/macOS)"; exit 1; }
T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT
cat > "$T/vs.vert" <<'GLSL'
#version 450
layout(location = 0) in vec3 pos;
void main() { gl_Position = vec4(pos.xy, pos.z, 1.0); }
GLSL
cat > "$T/fs.frag" <<'GLSL'
#version 450
layout(push_constant) uniform P { vec4 col; } p;
layout(location = 0) out vec4 o;
void main() { o = p.col; }
GLSL
"$SDK/bin/glslc" -mfmt=num -o "$T/vs.inc" "$T/vs.vert"
"$SDK/bin/glslc" -mfmt=num -o "$T/fs.inc" "$T/fs.frag"
{ echo "static const uint32_t vs_spv[] = {"; cat "$T/vs.inc"; echo "};"
  echo "static const uint32_t fs_spv[] = {"; cat "$T/fs.inc"; echo "};"; } > "$T/shaders.h"
cc -O2 -Wall -I"$SDK/include" -I"$T" -o "$D/kk-fan-repro" "$D/kk-fan-repro.c" \
  -L"$SDK/lib" -lvulkan -Wl,-rpath,"$SDK/lib"
echo "$D/kk-fan-repro"
