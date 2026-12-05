# Sharper final scale step: design (short)

## Intent

After upscaling (RTX VSR, Pixel Flow) or without it, the frame is fitted to the window with a bilinear
`vkCmdBlitImage` (`player/display.cpp`, `present()`). That softens small videos played fullscreen (720p is doubled to
1440p, then stretched 1.5x to 4K) and makes fine detail shimmer when a large frame is shrunk into a window. The user
watches mostly fullscreen, sometimes in a window: both directions should look better.

## Goals, non-goals

- Goal: a sharper enlargement and an alias-free reduction in the fit-to-window step, for every upscaler and for Off.
- Goal: no visible cost: well under 1 ms per frame at 4K on the RTX 5080 (`--stats` `present_ms`).
- Non-goals: FSR 1 or any sharpening (a possible later step on this pipeline), resampling in linear light, HDR, any
  change to the upscalers or the CUDA side.
- Anti-goal: halos or ringing around edges and text, or a paused frame that no longer redraws when the window changes.

## Approaches

- **A. A fragment shader replaces the blit (picked).** Draws the video in the render pass that already draws the UI;
  resamples the last frame on every redraw, as the blit does.
- B. FSR 1 (EASU + RCAS): best enlargement, but two passes and an intermediate image, enlargement only, and its
  sharpening is a look choice. Left for later, on top of A.
- C. Resample in CUDA into a window-sized buffer: no shaders, but more bytes per frame on the copy path and a paused
  frame must be recomputed on every resize.

## Design

- **Filter:** one fragment shader. Enlarging (fit scale >= 1): Catmull-Rom bicubic, sampled as 9 bilinear taps;
  output clamped to 0..1. Shrinking (scale < 1): the average of the source pixels each output pixel covers, sampled
  as an N x N grid of bilinear taps with N = ceil(1 / scale) capped at 4 (a 4x reduction; beyond that it softens a
  little more, acceptable for a window that small). Push constants: source size and the scale.
- **Where it draws:** the render pass `ui_pass_` (it loads the cleared image, then ImGui draws over it). The video is
  drawn first, with the viewport set to today's fit rectangle (same letterboxing maths as the blit). The pass is
  then needed every frame, so the path without ImGui (`ui_pass_` null) goes too: if the pass can't be made, startup
  fails as it would for a missing swapchain. *(my call)*
- **Vulkan pieces:** `img_` gains `VK_IMAGE_USAGE_SAMPLED_BIT` and sits in `SHADER_READ_ONLY_OPTIMAL` after each
  upload; an image view, a linear clamp-to-edge sampler, a one-binding descriptor set, a pipeline layout with push
  constants and a pipeline with a dynamic viewport and scissor, for the swapchain's format. All made once, next to
  `ui_pass_`; the descriptor is rewritten when `alloc()` remakes `img_`.
- **Shader build:** the GLSL source lives in `player/scale.frag` (and a fullscreen-triangle vertex shader). CMake
  compiles both with the Vulkan SDK's `glslc` (`Vulkan::glslc`, already part of `find_package(Vulkan)`) into a
  generated header of SPIR-V words, embedded in the executable: nothing new to ship, same on Linux. *(my call)*
- **Colour:** sampled as stored (sRGB-encoded values in a UNORM image), as the blit does today.

## Left to the builder

- Exact tap placement for the shrink grid; the vertex shader's form.
- How to check it: the codec matrix and `--uitest` must still pass; `--stats` must show `present_ms` at or below
  today's; a side-by-side look at a 720p clip fullscreen and a 4K clip in a small window, before and after.
