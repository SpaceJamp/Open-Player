#pragma once
// The resampling shaders (scale.vert, scale.frag) as SPIR-V, compiled at build time by the Vulkan SDK's glslc.
#include <cstdint>

inline constexpr uint32_t SCALE_VERT[] = {
#include "scale.vert.inc"
};
inline constexpr uint32_t SCALE_FRAG[] = {
#include "scale.frag.inc"
};
