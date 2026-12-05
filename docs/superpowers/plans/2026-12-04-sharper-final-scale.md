# Sharper Final Scale Step Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Replace the bilinear blit that fits each frame to the window with a shader: Catmull-Rom when enlarging, an area average when shrinking.

**Architecture:** Two GLSL shaders (a fullscreen triangle and the resampler) are compiled at build time by the Vulkan SDK's `glslc` into a generated header and embedded in the executable. `Display` samples its frame image with them inside the render pass that already draws the UI, viewport set to the same fit rectangle the blit used.

**Tech Stack:** C++20, Vulkan 1.1 (classic render pass, no dynamic rendering: WSL's dzn lacks it), GLSL 450 via `glslc`, CMake 3.24.

**Spec:** `docs/superpowers/specs/2026-12-04-sharper-final-scale-design.md`

## Global Constraints

- Enlarging (fit scale >= 1): Catmull-Rom bicubic as 9 bilinear taps, output clamped to 0..1.
- Shrinking (scale < 1): an N x N grid of bilinear taps over each output pixel's footprint, N = ceil(1 / scale), capped at 4.
- No visible cost: `--stats` `present_ms` at or below today's, well under 1 ms at 4K on the RTX 5080.
- The video draws in `ui_pass_`; the path without that pass goes (startup fails if it can't be made).
- Shaders built into `open-player.exe` from `player/scale.vert` / `player/scale.frag`; nothing new for the installer.
- Colour sampled as stored (UNORM image, no sRGB conversion), as the blit does.

## Review Focus

- A paused frame must still redraw correctly when the window is resized or toggled fullscreen (the shader resamples the last frame, as the blit did).
- A minimised window (swapchain extent 0) must not crash or spin: today's `make_swapchain` handling stays in charge.
- Scale exactly 1 (a 4K video on a 4K screen, upscaling off) must show the frame unchanged: Catmull-Rom at pixel centres returns the pixel itself.
- Swapchains in BGRA as well as RGBA: the pipeline uses the swapchain's own `format_`.
- Letterboxing: the area outside the fit rectangle stays black, under the UI.

---

### Task 1: Shaders, compiled into the executable

**Files:**
- Create: `player/scale.vert`, `player/scale.frag`
- Modify: `player/CMakeLists.txt` (a `glslc` custom command producing `${CMAKE_CURRENT_BINARY_DIR}/scale_shaders.h`; `open-player` depends on it)
- Modify: `player/display.cpp` (the selftest below lives with the display code: add `int display_selftest()`), `player/display.h`, `player/selftest.cpp` (register it)

**Interfaces:**
- Produces: `scale_shaders.h` defining `inline constexpr uint32_t SCALE_VERT[] = {...}; inline constexpr uint32_t SCALE_FRAG[] = {...};` (SPIR-V words, from `glslc -mfmt=num`).
- Produces: fragment shader inputs: binding 0 = `sampler2D src` (linear filtering, clamp to edge); push constants `vec2 src_size` (pixels), `vec2 dst_size` (fit-rectangle pixels); `gl_FragCoord` relative to the viewport origin gives the output pixel.

- [ ] **Step 1: Write the failing test** in `display_selftest()`:

```cpp
check(sizeof SCALE_VERT > 20 && SCALE_VERT[0] == 0x07230203u);  // SPIR-V magic
check(sizeof SCALE_FRAG > 20 && SCALE_FRAG[0] == 0x07230203u);
```

- [ ] **Step 2: Build; expect it to fail** (`scale_shaders.h` not found).
Run: `powershell -ExecutionPolicy Bypass -File .superpowers/sdd/2026-11-26-trt-rtx-engine/bt.ps1`

- [ ] **Step 3: Write the shaders and the CMake step.** `scale.vert`: one triangle covering the viewport from `gl_VertexIndex`, no vertex buffer. `scale.frag`: scale = `dst_size / src_size`; scale >= 1: Catmull-Rom (the 9-tap bilinear form: weights per axis, middle two taps merged into one bilinear fetch), clamp to 0..1; scale < 1: N x N bilinear taps spread evenly over the footprint, N = min(4, ceil(1 / scale)) per axis. CMake: `add_custom_command(OUTPUT scale_shaders.h COMMAND Vulkan::glslc -mfmt=num ...)` for each shader, wrapping the output in the two arrays (a tiny CMake script, like `build_info.cmake`).

- [ ] **Step 4: Build and run the tests; expect** `ui checks passed`, `uitest exit 0`.

- [ ] **Step 5: Commit** `feat(display): resampling shaders, compiled into the player`

### Task 2: Draw the frame with them instead of the blit

**Files:**
- Modify: `player/display.cpp` (`alloc`, `init_imgui`, `present`, destructor), `player/display.h` (new members)

**Interfaces:**
- Consumes: `SCALE_VERT`, `SCALE_FRAG`, the push-constant layout from Task 1.
- Produces: no new public API; `Display::present(int w, int h, cudaStream_t, bool new_frame)` behaves as before, drawing the frame with the shader.

- [ ] **Step 1: Image and descriptor.** `alloc`: `img_` usage adds `VK_IMAGE_USAGE_SAMPLED_BIT` (drop `TRANSFER_SRC_BIT`); create `img_view_`. After each upload in `present`, transition `img_` to `SHADER_READ_ONLY_OPTIMAL` (not `TRANSFER_SRC_OPTIMAL`).
- [ ] **Step 2: Pipeline, made in `init_imgui` next to `ui_pass_`.** Members: `sampler_` (linear, clamp to edge), `scale_set_layout_`, `scale_pool_`, `scale_set_` (one combined image sampler, written with `img_view_` once both exist), `scale_layout_` (push constants: 4 floats, fragment stage), `scale_pipe_` (the two modules, no vertex input, triangle list, dynamic viewport and scissor, no blending, `ui_pass_` subpass 0). Any failure fails `init_imgui`, and the player won't start without it.
- [ ] **Step 3: `present`.** Keep the clear. Replace the blit: inside `ui_pass_` (begun every frame now), when `has_image_`, bind the pipeline and set, set viewport and scissor to today's fit rectangle (`x0, y0, dw, dh`), push `{w, h, dw, dh}`, draw 3 vertices; then ImGui draws as before. Remove the no-UI branch. Destroy the new objects in `~Display`.
- [ ] **Step 4: Verify.**
  - Build and tests: `bt.ps1` ends with `ui checks passed`, `uitest exit 0`.
  - Codecs: `OPEN_PLAYER=build-win/open-player.exe bash tests/codecs.sh` (with the add-on's ffmpeg on PATH): all PASS.
  - Cost: play a 1080p clip with `--stats` before (main) and after: `present_ms` not higher.
  - Look: a 720p clip fullscreen and a 4K clip in a ~1280x720 window, before and after, side by side (screenshots); a paused frame redrawn while resizing; minimise and restore.
- [ ] **Step 5: Commit** `feat(display): sharper fit to the window (bicubic up, area average down)`
