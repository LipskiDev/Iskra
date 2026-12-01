#pragma once

#include <string>
#include <cstdint>
#include <cstddef>
#include <limits>
#include <glm/glm.hpp>

namespace Iskra {
struct Material {
  glm::vec4 baseColorFactor{1.0f};

  glm::vec3 emissiveFactor{0.0f};
  float metallicFactor = 0.0f;
  
  float roughnessFactor = 1.0f;
  float transmissionFactor = 0.0f;
  float indexOfRefraction = 1.0f;
  float volumeThickness = 0.0f;
  
  float attenuationDistance = std::numeric_limits<float>::infinity();
  glm::vec3 attenuationColor{1.0f};
  
  // Indices into AssetRegistry's texture storage; -1 means no texture.
  int32_t baseColorTextureIndex = 0;
  int32_t metallicRoughnessTextureIndex = 0;
  int32_t normalTextureIndex = 0;
  int32_t occlusionTextureIndex = 0;
  
  int32_t emissiveTextureIndex = 0;
  int32_t volumeThicknessTextureIndex = 0;
  glm::vec2 padding{0.0f};
};
static_assert(sizeof(Material) == 96, "Update DDGIMaterial.hlsli when changing Material layout");
static_assert(offsetof(Material, volumeThickness) == 44);
static_assert(offsetof(Material, attenuationDistance) == 48);
static_assert(offsetof(Material, attenuationColor) == 52);
static_assert(offsetof(Material, baseColorTextureIndex) == 64);
static_assert(offsetof(Material, volumeThicknessTextureIndex) == 84);
static_assert(offsetof(Material, padding) == 88);
}  // namespace Iskra
