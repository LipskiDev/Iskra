#pragma once

#include <experiments/Experiment.h>
#include <assets/AssetRegistry.h>
#include <graphics/render_instance.h>

#include <glm/ext/vector_float3.hpp>
#include <glm/ext/vector_float2.hpp>
#include <cstdint>
#include <cstddef>

#include <scene/World.h>

namespace Iskra::RTPT {

enum class MaterialType : uint32_t { Lambertian, Metal, Dielectric, Emissive };

struct AnalyticalSphereComponent {
  float radius;
  MaterialHandle material;
};

struct PathTracingMaterialGpu {
  glm::vec3 baseColor;
  float metallic;

  glm::vec3 emission;
  float roughness;

  float transmission;
  float ior;
  float volumeThickness;
  float attenuationDistance;

  glm::vec3 attenuationColor;
  uint32_t baseColorTextureIndex;

  uint32_t metallicRoughnessTextureIndex;
  uint32_t normalTextureIndex;
  uint32_t volumeThicknessTextureIndex;
  uint32_t padding0;
};

static_assert(sizeof(PathTracingMaterialGpu) == 80);
static_assert(offsetof(PathTracingMaterialGpu, volumeThickness) == 40);
static_assert(offsetof(PathTracingMaterialGpu, attenuationDistance) == 44);
static_assert(offsetof(PathTracingMaterialGpu, attenuationColor) == 48);
static_assert(offsetof(PathTracingMaterialGpu, baseColorTextureIndex) == 60);
static_assert(offsetof(PathTracingMaterialGpu, volumeThicknessTextureIndex) == 72);
static_assert(offsetof(PathTracingMaterialGpu, padding0) == 76);

struct AABBComponent {
  glm::vec3 min;
  float padding0;
  glm::vec3 max;
  float padding1;
};

struct Sphere {
  float center[3];
  float radius;
  uint32_t materialIndex;
  uint32_t lightIndex = UINT32_MAX;
  uint32_t padding[2];
};

static_assert(sizeof(Sphere) == 32);

struct RTVertex {
  glm::vec3 position;
  glm::vec3 normal;
  glm::vec2 uv;
};

static_assert(sizeof(RTVertex) == 32);

struct TriangleInstanceData {
  uint32_t vertexOffset;
  uint32_t indexOffset;
  uint32_t materialIndex;
  uint32_t lightIndexBase = UINT32_MAX;
};

static_assert(sizeof(TriangleInstanceData) == 16);

enum class LightSourceType : uint32_t { Sphere = 0, Triangle = 1, PointLight = 2, SpotLight = 3, };

struct LightSourceEntry {
  glm::vec3 emission;
  LightSourceType type;
  glm::vec4 data0;
  glm::vec4 data1;
  glm::vec4 data2;
  glm::vec4 data3;
};

struct HomogeneousMedium {
  glm::vec3 sigmaA;
  float g;
  glm::vec3 sigmaS;
  float padding;
  glm::vec3 volumeMin;
  float padding1;
  glm::vec3 volumeMax;
  float padding2;
};

static_assert(sizeof(HomogeneousMedium) == 64);

class RTPTExperiment : public Experiment {
 public:
  void OnInit(nvrhi::IDevice *device,
              const nvrhi::FramebufferInfo &framebufferInfo) override;
  ~RTPTExperiment() = default;

  void OnUpdate(float deltaTime) override;
  void OnInput(float deltaTime, Input &input) override;
  void OnRender(FrameContext &frame) override;
  void OnUiRender(FrameContext &frame) override;
  void OnDestroy() override;
  void OnResize(int width, int height) override;

  std::string_view GetName() const override;

 private:
  void CreateOutput(uint32_t width, uint32_t height, nvrhi::Format format);

  void CreateSceneEntities();
  void ExtractScene();
  void UploadScene();
  void BuildAccelerationStructures();

  void ExtractLightSources();

  struct UniformBuffer {
    float cameraPosition[3];
    float tanHalfFovY;
    float cameraDirection[3];
    int frame;
    int seed;
    int showUvs;
    int useCosineWeightedSampling;
    int lightSourceCount;
    int enableNEE;
    int amountBounces;
    int padding[2];
  };

  static_assert(sizeof(UniformBuffer) == 64);

  nvrhi::rt::AccelStructHandle m_SphereBLAS;
  nvrhi::rt::AccelStructHandle m_CuboidBLAS;
  std::vector<nvrhi::rt::AccelStructHandle> m_TriangleBLASes;
  nvrhi::rt::AccelStructHandle m_TLAS;
  std::vector<nvrhi::rt::InstanceDesc> m_Instances;
  nvrhi::rt::PipelineHandle m_Pipeline;
  nvrhi::rt::ShaderTableHandle m_ShaderTable;
  nvrhi::TextureHandle m_Output;
  nvrhi::TextureHandle m_AccumulationTexture;
  nvrhi::BindingSetHandle m_RayTracingBindingSet;
  nvrhi::BufferHandle m_AabbsBuffer;
  nvrhi::BufferHandle m_SpheresBuffer;
  nvrhi::BufferHandle m_VerticesBuffer;
  nvrhi::BufferHandle m_IndicesBuffer;
  nvrhi::BufferHandle m_MaterialsBuffer;
  nvrhi::BufferHandle m_TriangleInstancesBuffer;
  nvrhi::BufferHandle m_UniformBuffer;
  nvrhi::BufferHandle m_MediumBuffer;
  nvrhi::BufferHandle m_LightSourcesBuffer;
  nvrhi::BindingLayoutHandle m_RayTracingBindingLayout;
  nvrhi::SamplerHandle m_MaterialSampler;

  int m_Seed = 0;
  int m_Frame = 0;
  glm::vec3 m_CameraPosition{0.0f, 0.0f, 3.0f};
  glm::vec3 m_CameraDirection{0.0f, 0.0f, -1.0f};
  glm::vec2 m_LastMousePosition{0.0f};
  float m_CameraYaw = 0.0f;
  float m_CameraPitch = 0.0f;
  bool m_WasLooking = false;

  bool m_ShowUvs = false;
  bool m_UseCosineWeightedSampling = true;
  bool m_EnableNEE = true;
  int m_AmountBounces = 2;

  // Medium Data
  glm::vec3 m_VolumeOrigin{0.0f};
  glm::vec3 m_VolumeSize{1.0f};
  bool m_VolumeDirty = false;
  glm::vec3 m_ScatteringCoefficient{0.0f, 0.0f, 0.0f};
  glm::vec3 m_AbsorptionCoefficient{0.5f, 0.5f, 0.5f};
  float m_PhaseFunctionG = 0.0f;

  World m_World;
  AssetRegistry m_AssetRegistry;
  std::vector<RenderInstance> m_RenderInstances;

  static constexpr uint32_t MaxSpheres = 488;

  std::vector<Sphere> spheres;
  std::vector<RTVertex> vertices;
  std::vector<uint32_t> indices;
  std::vector<PathTracingMaterialGpu> m_Materials;
  std::vector<MaterialHandle> m_MaterialSources;
  std::vector<TriangleInstanceData> triangleInstances;
  std::vector<nvrhi::rt::GeometryAABB> bounds;
  std::vector<LightSourceEntry> m_LightSources;
};
}  // namespace Iskra::RTPT
