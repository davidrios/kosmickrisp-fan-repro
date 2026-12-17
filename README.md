# kosmickrisp-fan-repro

Triangle fans became about 16 times slower on KosmicKrisp (Mesa's Vulkan
driver on Metal) with Mesa commit `0126f4388a5` ("kk: One MTL4CommandBuffer
per VkCommandBuffer"), and Mesa 26.3.1 still has it.

Metal has no triangle fans, so KosmicKrisp unrolls a fan draw with a compute
dispatch. Since that commit, compute work in the middle of rendering splits
the render pass, as its message says; on a tile-based GPU each split stores
and reloads the attachments. A Direct3D 9 game on DXVK, which passes fans
through as `VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN`, dropped from 31 to 9-11
frames per second.

This program draws 600 small meshes (6 triangles each) into one dynamic
rendering instance, offscreen with a depth buffer, and prints the time per
frame with every draw a triangle list, every draw a fan, one draw in four a
fan, and every draw an indexed fan.

## Results (MacBook Air M1, macOS 26)

| Driver | list | fan | mixed | indexed fan |
|---|---|---|---|---|
| Mesa `b260c3974b2` (just before) | 0.61 ms | 8.3 ms | 4.0 ms | 9.0 ms |
| Mesa `0126f4388a5` | 0.56 ms | 131.6 ms | 35.2 ms | 133.5 ms |
| Mesa 26.3.1 | 0.54 ms | 134.7 ms | 35.3 ms | 133.7 ms |
| Mesa 26.3.1, the commit reverted | 0.65 ms | 9.2 ms | 4.8 ms | 9.7 ms |

## Build and run

Needs the Vulkan SDK (headers, loader, `glslc`).

```sh
./build.sh
VK_ICD_FILENAMES=/path/to/kosmickrisp_icd.json ./kk-fan-repro
```

Arguments: `[draws] [frames] [width height]`.
