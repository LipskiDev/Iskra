#include <experiments/RTPT.h>

#include <iostream>
#include <fstream>
#include <vector>
#include <stdexcept>
#include <iterator>
#include <cmath>
#include <imgui.h>
#include <glm/ext/vector_float3.hpp>
#include <glm/ext/vector_float2.hpp>
#include <glm/common.hpp>
#include <glm/geometric.hpp>
#include <glm/trigonometric.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <graphics/ModelTraversal.h>
#include <scene/components/Components.h>

namespace {
std::vector<char> ReadBinary(const char *path) {
  std::ifstream file(path, std::ios::binary);

  if (!file) {
    throw std::runtime_error(std::string("Cannot open shader: ") + path);
  }

  std::vector<char> bytes{std::istreambuf_iterator<char>(file),
                          std::istreambuf_iterator<char>()};

  if (bytes.empty()) {
    throw std::runtime_error(std::string("Shader is empty: ") + path);
  }

  return bytes;
}

Iskra::RTPT::PathTracingMaterialGpu ConvertToPathTracingMaterial(
    const Iskra::Material &material) {
  return {
      .baseColor = glm::vec3(material.baseColorFactor),
      .metallic = material.metallicFactor,
      .emission = material.emissiveFactor,
      .roughness = material.roughnessFactor,
      .transmission = material.transmissionFactor,
      .ior = material.indexOfRefraction,
      .volumeThickness = material.volumeThickness,
      .attenuationDistance = material.attenuationDistance,
      .attenuationColor = material.attenuationColor,
      .baseColorTextureIndex = (uint32_t)material.baseColorTextureIndex,
      .metallicRoughnessTextureIndex =
          (uint32_t)material.metallicRoughnessTextureIndex,
      .normalTextureIndex = (uint32_t)material.normalTextureIndex,
      .volumeThicknessTextureIndex =
          (uint32_t)material.volumeThicknessTextureIndex,
  };
}

}  // namespace

namespace Iskra::RTPT {
void RTPTExperiment::OnInit(nvrhi::IDevice *device,
                            const nvrhi::FramebufferInfo &framebufferInfo) {
  m_Device = device;
  if (!device->queryFeatureSupport(nvrhi::Feature::RayTracingPipeline)) {
    throw std::runtime_error("Ray tracing pipelines are unsupported");
  }

  m_AssetRegistry.Initialize(m_Device);

  nvrhi::SamplerDesc samplerDesc;
  samplerDesc.setAllFilters(true);
  samplerDesc.setAllAddressModes(nvrhi::SamplerAddressMode::Wrap);
  m_MaterialSampler = device->createSampler(samplerDesc);
  if (!m_MaterialSampler) {
    throw std::runtime_error("Failed to create material sampler");
  }

  m_UniformBuffer = device->createBuffer(
      nvrhi::BufferDesc()
          .setByteSize(sizeof(UniformBuffer))
          .setStructStride(sizeof(UniformBuffer))
          .setInitialState(nvrhi::ResourceStates::ShaderResource)
          .setKeepInitialState(true)
          .setDebugName("Uniform Buffer")
          .setIsConstantBuffer(true));

  if (!m_UniformBuffer) {
    throw std::runtime_error("Failed to create uniform buffer");
  }

  m_MediumBuffer = device->createBuffer(
      nvrhi::BufferDesc()
          .setByteSize(sizeof(HomogeneousMedium))
          .setStructStride(sizeof(HomogeneousMedium))
          .setInitialState(nvrhi::ResourceStates::ShaderResource)
          .setKeepInitialState(true)
          .setDebugName("Medium Buffer")
          .setIsConstantBuffer(true));

  if (!m_MediumBuffer) {
    throw std::runtime_error("Failed to create medium buffer");
  }

  const auto shaderBytes = ReadBinary(ISKRA_SHADER_DIR "/rtpt.lib.dxil");

  auto library =
      device->createShaderLibrary(shaderBytes.data(), shaderBytes.size());
  if (!library) {
    throw std::runtime_error("Failed to create shader library");
  }

  auto rayGen = library->getShader("RayGen", nvrhi::ShaderType::RayGeneration);
  auto miss = library->getShader("Miss", nvrhi::ShaderType::Miss);
  auto shadowMiss = library->getShader("ShadowMiss", nvrhi::ShaderType::Miss);
  auto intersection =
      library->getShader("SphereIntersection", nvrhi::ShaderType::Intersection);
  auto cuboidIntersection =
      library->getShader("CuboidIntersection", nvrhi::ShaderType::Intersection);
  auto closestHitSphere =
      library->getShader("SphereClosestHit", nvrhi::ShaderType::ClosestHit);
  auto closestHitTriangle =
      library->getShader("TriangleClosestHit", nvrhi::ShaderType::ClosestHit);
  auto closestHitCuboid =
      library->getShader("CuboidClosestHit", nvrhi::ShaderType::ClosestHit);

  if (!rayGen || !miss || !intersection || !cuboidIntersection ||
      !closestHitSphere || !closestHitTriangle || !closestHitCuboid ||
      !shadowMiss) {
    throw std::runtime_error("Failed to get shaders from library");
  }

  nvrhi::BindingLayoutDesc bindingLayoutDesc{};
  bindingLayoutDesc.visibility = nvrhi::ShaderType::AllRayTracing;
  bindingLayoutDesc.bindings = {
      nvrhi::BindingLayoutItem::RayTracingAccelStruct(0),
      nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1),
      nvrhi::BindingLayoutItem::StructuredBuffer_SRV(2),
      nvrhi::BindingLayoutItem::StructuredBuffer_SRV(3),
      nvrhi::BindingLayoutItem::StructuredBuffer_SRV(4),
      nvrhi::BindingLayoutItem::StructuredBuffer_SRV(5),
      nvrhi::BindingLayoutItem::StructuredBuffer_SRV(6),
      nvrhi::BindingLayoutItem::Texture_UAV(0),
      nvrhi::BindingLayoutItem::Texture_UAV(1),
      nvrhi::BindingLayoutItem::Sampler(0),
      nvrhi::BindingLayoutItem::ConstantBuffer(0),
      nvrhi::BindingLayoutItem::ConstantBuffer(1)};
  m_RayTracingBindingLayout = device->createBindingLayout(bindingLayoutDesc);
  if (!m_RayTracingBindingLayout) {
    throw std::runtime_error("Failed to create ray tracing binding layout");
  }

  nvrhi::rt::PipelineDesc desc{};
  desc.addBindingLayout(m_RayTracingBindingLayout);

  desc.addShader(
      nvrhi::rt::PipelineShaderDesc().setExportName("RayGen").setShader(
          rayGen));
  desc.addShader(
      nvrhi::rt::PipelineShaderDesc().setExportName("Miss").setShader(miss));
  desc.addShader(nvrhi::rt::PipelineShaderDesc()
                     .setExportName("ShadowMiss")
                     .setShader(shadowMiss));

  desc.addHitGroup(nvrhi::rt::PipelineHitGroupDesc()
                       .setExportName("TriangleHitGroup")
                       .setClosestHitShader(closestHitTriangle));
  desc.addHitGroup(nvrhi::rt::PipelineHitGroupDesc()
                       .setExportName("SphereHitGroup")
                       .setClosestHitShader(closestHitSphere)
                       .setIntersectionShader(intersection)
                       .setIsProceduralPrimitive(true));
  desc.addHitGroup(nvrhi::rt::PipelineHitGroupDesc()
                       .setExportName("CuboidHitGroup")
                       .setClosestHitShader(closestHitCuboid)
                       .setIntersectionShader(cuboidIntersection)
                       .setIsProceduralPrimitive(true));

  desc.addBindingLayout(m_AssetRegistry.GetBindlessTextureBindingLayout());

  // HitPayload: 6 floats and 4 uints; ShadowRayPayload is smaller.
  desc.maxPayloadSize = 6 * sizeof(float) + 4 * sizeof(uint32_t);
  desc.maxAttributeSize = 3 * sizeof(float);
  desc.maxRecursionDepth = 2;

  m_Pipeline = device->createRayTracingPipeline(desc);
  if (!m_Pipeline) {
    throw std::runtime_error("Failed to create ray tracing pipeline");
  }

  m_ShaderTable = m_Pipeline->createShaderTable();
  if (!m_ShaderTable) {
    throw std::runtime_error("Failed to create ray tracing shader table");
  }
  m_ShaderTable->setRayGenerationShader("RayGen");
  m_ShaderTable->addMissShader("Miss");
  m_ShaderTable->addMissShader("ShadowMiss");
  m_ShaderTable->addHitGroup("TriangleHitGroup");
  m_ShaderTable->addHitGroup("SphereHitGroup");
  m_ShaderTable->addHitGroup("CuboidHitGroup");

  CreateSceneEntities();
  ExtractScene();
  UploadScene();
  BuildAccelerationStructures();
}

void RTPTExperiment::CreateOutput(uint32_t width, uint32_t height,
                                  nvrhi::Format format) {
  nvrhi::TextureDesc desc{};
  desc.width = width;
  desc.height = height;
  desc.format = format;
  desc.isUAV = true;
  desc.initialState = nvrhi::ResourceStates::UnorderedAccess;
  desc.keepInitialState = true;
  desc.debugName = "RTPT Output";
  auto output = m_Device->createTexture(desc);
  if (!output) {
    throw std::runtime_error("Failed to create ray tracing output texture");
  }

  nvrhi::TextureDesc accumulationDesc{};
  accumulationDesc.width = width;
  accumulationDesc.height = height;
  accumulationDesc.format = nvrhi::Format::RGBA32_FLOAT;
  accumulationDesc.isUAV = true;
  accumulationDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
  accumulationDesc.keepInitialState = true;
  accumulationDesc.debugName = "RTPT Accumulation";
  m_AccumulationTexture = m_Device->createTexture(accumulationDesc);
  if (!m_AccumulationTexture) {
    throw std::runtime_error(
        "Failed to create ray tracing accumulation texture");
  }

  nvrhi::BindingSetDesc bindings{};
  bindings.bindings = {
      nvrhi::BindingSetItem::RayTracingAccelStruct(0, m_TLAS),
      nvrhi::BindingSetItem::StructuredBuffer_SRV(1, m_SpheresBuffer),
      nvrhi::BindingSetItem::StructuredBuffer_SRV(2, m_VerticesBuffer),
      nvrhi::BindingSetItem::StructuredBuffer_SRV(3, m_IndicesBuffer),
      nvrhi::BindingSetItem::StructuredBuffer_SRV(4, m_MaterialsBuffer),
      nvrhi::BindingSetItem::StructuredBuffer_SRV(5, m_TriangleInstancesBuffer),
      nvrhi::BindingSetItem::StructuredBuffer_SRV(6, m_LightSourcesBuffer),
      nvrhi::BindingSetItem::Texture_UAV(0, output),
      nvrhi::BindingSetItem::Texture_UAV(1, m_AccumulationTexture),
      nvrhi::BindingSetItem::Sampler(0, m_MaterialSampler),
      nvrhi::BindingSetItem::ConstantBuffer(0, m_UniformBuffer),
      nvrhi::BindingSetItem::ConstantBuffer(1, m_MediumBuffer)};
  auto bindingSet =
      m_Device->createBindingSet(bindings, m_RayTracingBindingLayout);
  if (!bindingSet) {
    throw std::runtime_error("Failed to create ray tracing binding set");
  }
  m_Output = output;
  m_RayTracingBindingSet = bindingSet;
}

void RTPTExperiment::CreateSceneEntities() {
  auto addSphere = [&](const std::string &name, const glm::vec3 &position,
                       float radius, const Iskra::Material &material) {
    Entity entity = m_World.CreateEntity(name);
    TransformComponent &transform = entity.AddComponent<TransformComponent>();
    transform.translation = position;
    entity.AddComponent<AnalyticalSphereComponent>(AnalyticalSphereComponent{
        .radius = radius, .material = m_AssetRegistry.AddMaterial(material)});
  };

  // Procedural materials have no textures. Material's current defaults are 0,
  // so explicitly use the invalid index to avoid sampling an unrelated texture.
  auto makeMaterial = [](const glm::vec3 &color, float metallic,
                         float transmission, float roughness, float ior) {
    Iskra::Material material{};
    material.baseColorFactor = glm::vec4(color, 1.0f);
    material.metallicFactor = metallic;
    material.transmissionFactor = transmission;
    material.roughnessFactor = roughness;
    material.indexOfRefraction = ior;
    material.attenuationColor = glm::vec3(1.0f);
    material.attenuationDistance = std::numeric_limits<float>::infinity();
    material.volumeThickness = 0.0f;
    material.baseColorTextureIndex = -1;
    material.metallicRoughnessTextureIndex = -1;
    material.normalTextureIndex = -1;
    material.occlusionTextureIndex = -1;
    material.emissiveTextureIndex = -1;
    material.volumeThicknessTextureIndex = -1;
    return material;
  };

  // From the camera, front to back: plastic, silver, gold, clear glass,
  // tinted glass, a partially transmitting dielectric, and a metallic blend.
  // Left to right, each row varies only roughness.
  const float roughnessValues[] = {0.0f, 0.15f, 0.35f, 0.65f, 1.0f};
  struct MaterialRow {
    const char *name;
    glm::vec3 color;
    float metallic;
    float transmission;
    float ior;
  };
  const MaterialRow rows[] = {
      {"Red plastic", {0.65f, 0.06f, 0.03f}, 0.0f, 0.0f, 1.5f},
      {"Silver metal", {0.95f, 0.93f, 0.88f}, 1.0f, 0.0f, 1.5f},
      {"Gold metal", {1.0f, 0.71f, 0.29f}, 1.0f, 0.0f, 1.5f},
      {"Clear glass", {1.0f, 1.0f, 1.0f}, 0.0f, 1.0f, 1.5f},
      {"Tinted glass", {0.35f, 0.85f, 0.65f}, 0.0f, 1.0f, 1.5f},
      {"Partial transmission", {0.65f, 0.75f, 0.95f}, 0.0f, 0.5f, 1.5f},
      {"Metallic blend", {0.65f, 0.3f, 0.08f}, 0.5f, 0.0f, 1.5f},
  };
  for (int row = 0; row < 7; ++row) {
    for (int column = 0; column < 5; ++column) {
      const MaterialRow &settings = rows[row];
      const float roughness = roughnessValues[column];
      addSphere(std::string(settings.name) + " roughness " +
                    std::to_string(roughness),
                {3.0f * (column - 2), 0.0f, 9.0f - 3.0f * row}, 1.0f,
                makeMaterial(settings.color, settings.metallic,
                             settings.transmission, roughness, settings.ior));
    }
  }

  addSphere("Matte ground", {0.0f, -1001.0f, 0.0f}, 1000.0f,
            makeMaterial({0.1f, 0.45f, 0.2f}, 0.0f, 0.0f, 1.0f, 1.5f));
  auto lightMaterial = makeMaterial({0.0f, 0.0f, 0.0f}, 0.0f, 0.0f, 1.0f, 1.5f);
  lightMaterial.emissiveFactor = {18.0f, 16.0f, 13.0f};
  addSphere("Warm spherical area light", {-5.0f, 10.0f, 5.0f}, 2.0f,
            lightMaterial);

  m_AmountBounces = 8;
  m_CameraPosition = {0.0f, 17.0f, 25.0f};
  m_CameraYaw = 0.0f;
  m_CameraPitch = std::atan2(-17.0f, 26.0f);
  m_CameraDirection = glm::normalize(glm::vec3(0.0f, -17.0f, -26.0f));
  m_AssetRegistry.UpdateResourcesIfDirty();
}

void RTPTExperiment::ExtractScene() {
  spheres.clear();
  vertices.clear();
  indices.clear();
  m_Materials.clear();
  m_MaterialSources.clear();
  triangleInstances.clear();
  bounds.clear();
  m_RenderInstances.clear();

  const World &world = m_World;

  world.Query<TransformComponent, AnalyticalSphereComponent>().Each(
      [&](Entity entity, const TransformComponent &transform,
          const AnalyticalSphereComponent &sphere) {
        const glm::vec3 center = transform.translation;
        const float radius = sphere.radius;
        const Iskra::Material &material =
            m_AssetRegistry.GetMaterial(sphere.material);

        const uint32_t materialIndex =
            static_cast<uint32_t>(m_Materials.size());
        m_MaterialSources.push_back(sphere.material);
        m_Materials.push_back(ConvertToPathTracingMaterial(material));

        spheres.push_back({.center = {center.x, center.y, center.z},
                           .radius = radius,
                           .materialIndex = materialIndex});

        bounds.push_back({center.x - radius, center.y - radius,
                          center.z - radius, center.x + radius,
                          center.y + radius, center.z + radius});
      });

  // AABB for medium volume
  bounds.push_back({0.5f, 0.5f, 0.5f, 1.5f, 1.5f, 1.5f});

  world.Query<TransformComponent, MeshComponent>().Each(
      [&](Entity entity, const TransformComponent &transform,
          const MeshComponent &mesh) {
        m_RenderInstances.push_back({
            .entity = entity.GetId(),
            .mesh = mesh.mesh,
            .material = mesh.material,
            .worldTransform = transform.worldTransform,
            .visibilityMask = mesh.visibilityMask,
        });
      });

  world.Query<TransformComponent, ModelComponent>().Each(
      [&](Entity entity, const TransformComponent &transform,
          const ModelComponent &model) {
        CollectRenderInstances(m_AssetRegistry.GetModel(model.model).root,
                               transform.worldTransform, entity.GetId(),
                               model.visibilityMask, m_RenderInstances);
      });

  for (const RenderInstance &instance : m_RenderInstances) {
    const MeshData &meshData = m_AssetRegistry.GetMesh(instance.mesh);
    const uint32_t vertexOffset = static_cast<uint32_t>(vertices.size());
    const uint32_t indexOffset = static_cast<uint32_t>(indices.size());
    const uint32_t materialIndex = static_cast<uint32_t>(m_Materials.size());

    vertices.reserve(vertices.size() + meshData.vertices.size());
    for (const Vertex &vertex : meshData.vertices) {
      vertices.push_back({.position = vertex.position,
                          .normal = vertex.normal,
                          .uv = vertex.uv});
    }
    indices.insert(indices.end(), meshData.indices.begin(),
                   meshData.indices.end());

    const Iskra::Material &sourceMaterial =
        m_AssetRegistry.GetMaterial(instance.material);
    m_MaterialSources.push_back(instance.material);
    m_Materials.push_back(ConvertToPathTracingMaterial(sourceMaterial));

    triangleInstances.push_back({.vertexOffset = vertexOffset,
                                 .indexOffset = indexOffset,
                                 .materialIndex = materialIndex});
  }

  ExtractLightSources();
}

void RTPTExperiment::UploadScene() {
  if (spheres.size() > MaxSpheres || bounds.size() != spheres.size() + 1 ||
      triangleInstances.size() != m_RenderInstances.size() ||
      (!triangleInstances.empty() && (vertices.empty() || indices.empty())) ||
      m_Materials.empty()) {
    throw std::runtime_error("Extracted RTPT scene exceeds buffer capacity");
  }

  m_AabbsBuffer = m_Device->createBuffer(
      nvrhi::BufferDesc()
          .setByteSize(sizeof(nvrhi::rt::GeometryAABB) *
                       bounds.size())
          .setStructStride(sizeof(nvrhi::rt::GeometryAABB))
          .setIsAccelStructBuildInput(true)
          .setInitialState(nvrhi::ResourceStates::AccelStructBuildInput)
          .setKeepInitialState(true)
          .setDebugName("RTPT AABBs"));

  auto createStructuredBuffer = [&](size_t byteSize, size_t stride,
                                    const char *debugName) {
    nvrhi::BufferHandle buffer = m_Device->createBuffer(
        nvrhi::BufferDesc()
            .setByteSize(std::max(byteSize, stride))
            .setStructStride(stride)
            .setInitialState(nvrhi::ResourceStates::ShaderResource)
            .setKeepInitialState(true)
            .setDebugName(debugName));
    if (!buffer) {
      throw std::runtime_error(std::string("Failed to create ") + debugName);
    }
    return buffer;
  };

  if (!m_AabbsBuffer) {
    throw std::runtime_error("Failed to create RTPT AABBs buffer");
  }
  m_SpheresBuffer = createStructuredBuffer(sizeof(Sphere) * spheres.size(),
                                           sizeof(Sphere), "RTPT Spheres");
  m_VerticesBuffer = createStructuredBuffer(sizeof(RTVertex) * vertices.size(),
                                            sizeof(RTVertex), "RTPT Vertices");
  m_IndicesBuffer = createStructuredBuffer(sizeof(uint32_t) * indices.size(),
                                           sizeof(uint32_t), "RTPT Indices");
  m_MaterialsBuffer = createStructuredBuffer(
      sizeof(PathTracingMaterialGpu) * m_Materials.size(),
      sizeof(PathTracingMaterialGpu), "RTPT Materials");
  m_TriangleInstancesBuffer = createStructuredBuffer(
      sizeof(TriangleInstanceData) * triangleInstances.size(),
      sizeof(TriangleInstanceData), "RTPT Triangle Instances");
  m_LightSourcesBuffer =
      createStructuredBuffer(sizeof(LightSourceEntry) * m_LightSources.size(),
                             sizeof(LightSourceEntry), "RTPT Light Sources");

  auto upload = m_Device->createCommandList();
  if (!upload) {
    throw std::runtime_error("Failed to create bounds upload command list");
  }
  upload->open();
  upload->writeBuffer(m_AabbsBuffer, bounds.data(),
                      sizeof(nvrhi::rt::GeometryAABB) *
                          bounds.size());
  upload->writeBuffer(m_SpheresBuffer, spheres.data(),
                      sizeof(Sphere) * spheres.size());
  if (!vertices.empty())
    upload->writeBuffer(m_VerticesBuffer, vertices.data(),
                        sizeof(RTVertex) * vertices.size());
  if (!indices.empty())
    upload->writeBuffer(m_IndicesBuffer, indices.data(),
                        sizeof(uint32_t) * indices.size());
  upload->writeBuffer(m_MaterialsBuffer, m_Materials.data(),
                      sizeof(PathTracingMaterialGpu) * m_Materials.size());
  if (!triangleInstances.empty())
    upload->writeBuffer(
        m_TriangleInstancesBuffer, triangleInstances.data(),
        sizeof(TriangleInstanceData) * triangleInstances.size());
  upload->writeBuffer(m_LightSourcesBuffer, m_LightSources.data(),
                      sizeof(LightSourceEntry) * m_LightSources.size());
  upload->close();
  m_Device->executeCommandList(upload);
}

void RTPTExperiment::BuildAccelerationStructures() {
  nvrhi::rt::GeometryAABBs aabbs;
  aabbs.setBuffer(m_AabbsBuffer);
  aabbs.setCount(
      static_cast<uint32_t>(spheres.size()));
  aabbs.setStride(sizeof(nvrhi::rt::GeometryAABB));

  nvrhi::rt::GeometryDesc geometry;
  geometry.setAABBs(aabbs);
  geometry.setFlags(nvrhi::rt::GeometryFlags::Opaque);

  nvrhi::rt::AccelStructDesc blasDesc{};
  blasDesc.bottomLevelGeometries = {geometry};
  blasDesc.buildFlags = nvrhi::rt::AccelStructBuildFlags::PreferFastTrace;
  blasDesc.debugName = "Sphere BLAS";
  m_SphereBLAS = m_Device->createAccelStruct(blasDesc);
  if (!m_SphereBLAS) {
    throw std::runtime_error("Failed to create sphere BLAS");
  }

  nvrhi::rt::GeometryAABBs cuboidAabb;
  cuboidAabb.setBuffer(m_AabbsBuffer)
      .setOffset(spheres.size() * sizeof(nvrhi::rt::GeometryAABB))
      .setCount(1)
      .setStride(sizeof(nvrhi::rt::GeometryAABB));
  nvrhi::rt::GeometryDesc cuboidGeometry;
  cuboidGeometry.setAABBs(cuboidAabb);
  cuboidGeometry.setFlags(nvrhi::rt::GeometryFlags::Opaque);
  nvrhi::rt::AccelStructDesc cuboidDesc;
  cuboidDesc.bottomLevelGeometries = {cuboidGeometry};
  cuboidDesc.buildFlags = nvrhi::rt::AccelStructBuildFlags::PreferFastTrace;
  cuboidDesc.debugName = "Medium Cuboid BLAS";
  m_CuboidBLAS = m_Device->createAccelStruct(cuboidDesc);
  if (!m_CuboidBLAS) {
    throw std::runtime_error("Failed to create cuboid BLAS");
  }

  m_TriangleBLASes.clear();
  m_TriangleBLASes.reserve(m_AssetRegistry.GetMeshCount());
  std::vector<nvrhi::rt::GeometryDesc> triangleGeometries;
  triangleGeometries.reserve(m_AssetRegistry.GetMeshCount());

  for (uint32_t meshIndex = 0; meshIndex < m_AssetRegistry.GetMeshCount();
       ++meshIndex) {
    const GpuMesh &mesh = m_AssetRegistry.GetGpuMesh(MeshHandle(meshIndex));

    nvrhi::rt::GeometryTriangles triangles{};
    triangles.vertexBuffer = mesh.vertexBuffer;
    triangles.vertexFormat = nvrhi::Format::RGB32_FLOAT;
    triangles.vertexOffset = offsetof(Vertex, position);
    triangles.vertexStride = sizeof(Vertex);
    triangles.vertexCount = mesh.vertexCount;
    triangles.indexBuffer = mesh.indexBuffer;
    triangles.indexFormat = nvrhi::Format::R32_UINT;
    triangles.indexCount = mesh.indexCount;

    nvrhi::rt::GeometryDesc triangleGeometry{};
    triangleGeometry.setTriangles(triangles);
    triangleGeometry.flags = nvrhi::rt::GeometryFlags::Opaque;
    triangleGeometries.push_back(triangleGeometry);

    nvrhi::rt::AccelStructDesc triangleBLASDesc{};
    triangleBLASDesc.bottomLevelGeometries = {triangleGeometry};
    triangleBLASDesc.buildFlags =
        nvrhi::rt::AccelStructBuildFlags::PreferFastTrace;
    triangleBLASDesc.debugName = "RTPT Triangle BLAS";
    auto triangleBLAS = m_Device->createAccelStruct(triangleBLASDesc);
    if (!triangleBLAS) {
      throw std::runtime_error("Failed to create triangle BLAS");
    }
    m_TriangleBLASes.push_back(triangleBLAS);
  }

  std::vector<nvrhi::rt::InstanceDesc> instances;
  instances.reserve(m_RenderInstances.size() + 2);
  for (uint32_t instanceIndex = 0; instanceIndex < m_RenderInstances.size();
       ++instanceIndex) {
    const RenderInstance &source = m_RenderInstances[instanceIndex];
    nvrhi::rt::InstanceDesc triangleInstance{};
    for (int row = 0; row < 3; ++row) {
      for (int column = 0; column < 4; ++column) {
        triangleInstance.transform[row * 4 + column] =
            source.worldTransform[column][row];
      }
    }
    triangleInstance.setBLAS(m_TriangleBLASes.at(source.mesh.GetIndex()))
        .setInstanceID(instanceIndex)
        .setInstanceMask(static_cast<uint8_t>(source.visibilityMask))
        .setInstanceContributionToHitGroupIndex(0);
    instances.push_back(triangleInstance);
  }

  nvrhi::rt::InstanceDesc sphereInstance{};
  sphereInstance.setBLAS(m_SphereBLAS)
      .setInstanceMask(0xff)
      .setInstanceContributionToHitGroupIndex(1);
  instances.push_back(sphereInstance);

  nvrhi::rt::InstanceDesc cuboidInstance{};
  for (int axis = 0; axis < 3; ++axis) {
    cuboidInstance.transform[axis * 4 + axis] = m_VolumeSize[axis];
    cuboidInstance.transform[axis * 4 + 3] =
        m_VolumeOrigin[axis] - 0.5f * m_VolumeSize[axis];
  }
  cuboidInstance.setBLAS(m_CuboidBLAS)
      .setInstanceMask(0x02)
      .setInstanceContributionToHitGroupIndex(2);
  instances.push_back(cuboidInstance);
  m_Instances = instances;

  nvrhi::rt::AccelStructDesc tlasDesc{};
  tlasDesc.isTopLevel = true;
  tlasDesc.topLevelMaxInstances = instances.size();
  tlasDesc.buildFlags = nvrhi::rt::AccelStructBuildFlags::PreferFastTrace;
  tlasDesc.debugName = "RTPT Mixed TLAS";
  m_TLAS = m_Device->createAccelStruct(tlasDesc);
  if (!m_TLAS) {
    throw std::runtime_error("Failed to create sphere TLAS");
  }

  auto build = m_Device->createCommandList();
  if (!build) {
    throw std::runtime_error(
        "Failed to create acceleration structure command list");
  }
  build->open();
  build->buildBottomLevelAccelStruct(m_SphereBLAS, &geometry, 1,
                                     blasDesc.buildFlags);
  build->buildBottomLevelAccelStruct(m_CuboidBLAS, &cuboidGeometry, 1,
                                     cuboidDesc.buildFlags);
  for (uint32_t meshIndex = 0; meshIndex < m_TriangleBLASes.size();
       ++meshIndex) {
    build->buildBottomLevelAccelStruct(
        m_TriangleBLASes[meshIndex], &triangleGeometries[meshIndex], 1,
        nvrhi::rt::AccelStructBuildFlags::PreferFastTrace);
  }
  build->buildTopLevelAccelStruct(m_TLAS, instances.data(), instances.size(),
                                  tlasDesc.buildFlags);
  build->close();
  m_Device->executeCommandList(build);
  if (!m_Device->waitForIdle()) {
    throw std::runtime_error("Failed to build RTPT acceleration structures");
  }
}

void RTPTExperiment::ExtractLightSources() {
  m_LightSources.clear();
  // For each sphere, check if emission is non-zero and add it to the light
  // sources list
  for (Sphere &sphere : spheres) {
    sphere.lightIndex = UINT32_MAX;
    PathTracingMaterialGpu material = m_Materials[sphere.materialIndex];
    if (glm::length(material.emission) > 0.0f) {
      LightSourceEntry lightSource{};
      lightSource.emission = material.emission;
      lightSource.type = LightSourceType::Sphere;
      glm::vec3 position =
          glm::vec3(sphere.center[0], sphere.center[1], sphere.center[2]);
      float radius = sphere.radius;
      lightSource.data0 = glm::vec4(position, radius);
      sphere.lightIndex = static_cast<uint32_t>(m_LightSources.size());
      m_LightSources.push_back(lightSource);
    }
  }

  // For each triangle instance, check if emission is non-zero and add it to the
  // light sources list
  for (size_t instanceIndex = 0; instanceIndex < triangleInstances.size();
       ++instanceIndex) {
    const RenderInstance &instance = m_RenderInstances[instanceIndex];

    TriangleInstanceData &triangleInstance = triangleInstances[instanceIndex];
    triangleInstance.lightIndexBase = UINT32_MAX;
    const PathTracingMaterialGpu material =
        m_Materials[triangleInstance.materialIndex];
    if (glm::length(material.emission) > 0.0f) {
      const MeshData &meshData = m_AssetRegistry.GetMesh(instance.mesh);

      // Triangle lights are appended in PrimitiveIndex() order.
      triangleInstance.lightIndexBase =
          static_cast<uint32_t>(m_LightSources.size());
      for (uint32_t i = 0; i < meshData.indices.size(); i += 3) {
        LightSourceEntry lightSource{};
        lightSource.emission = material.emission;
        lightSource.type = LightSourceType::Triangle;
        glm::vec3 v0 =
            instance.worldTransform *
            glm::vec4(meshData.vertices[meshData.indices[i + 0]].position,
                      1.0f);
        glm::vec3 v1 =
            instance.worldTransform *
            glm::vec4(meshData.vertices[meshData.indices[i + 1]].position,
                      1.0f);
        glm::vec3 v2 =
            instance.worldTransform *
            glm::vec4(meshData.vertices[meshData.indices[i + 2]].position,
                      1.0f);

        lightSource.data0 = glm::vec4(v0, 0.0f);
        lightSource.data1 = glm::vec4(v1, 0.0f);
        lightSource.data2 = glm::vec4(v2, 0.0f);
        m_LightSources.push_back(lightSource);
      }
    }
  }

  m_World.Query<TransformComponent, LightComponent>().Each(
      [&](Entity entity, const TransformComponent &transform,
          const LightComponent &light) {
        if (light.type == LightType::Point) {
          LightSourceEntry lightSource{};
          lightSource.emission = light.color * light.intensity;
          lightSource.type = LightSourceType::PointLight;
          lightSource.data0 = glm::vec4(transform.translation, light.range);
          m_LightSources.push_back(lightSource);
        } else if (light.type == LightType::Spot) {
          LightSourceEntry lightSource{};
          lightSource.type = LightSourceType::SpotLight;
          lightSource.emission = light.color * light.intensity;
          lightSource.data0 = glm::vec4(transform.translation, light.range);
          lightSource.data1 =
              glm::vec4(transform.rotation * glm::vec3(0.0f, 0.0f, -1.0f), 0.0);
          lightSource.data2 = glm::vec4(cos(light.innerConeAngle),
                                        cos(light.outerConeAngle), 0.0f, 0.0f);

          m_LightSources.push_back(lightSource);
        }
      });
}

void RTPTExperiment::OnUpdate(float deltaTime) {}

void RTPTExperiment::OnInput(float deltaTime, Input &input) {
  const auto [mouseX, mouseY] = input.GetMousePosition();
  const glm::vec2 mousePosition(mouseX, mouseY);
  const bool looking = input.IsMouseButtonPressed(GLFW_MOUSE_BUTTON_RIGHT);
  bool cameraChanged = false;

  if (looking && m_WasLooking) {
    const glm::vec2 delta = mousePosition - m_LastMousePosition;
    if (glm::dot(delta, delta) > 0.0f) {
      constexpr float mouseSensitivity = 0.005f;
      m_CameraYaw = std::remainder(m_CameraYaw + delta.x * mouseSensitivity,
                                   glm::two_pi<float>());
      m_CameraPitch = glm::clamp(m_CameraPitch - delta.y * mouseSensitivity,
                                 -glm::radians(89.0f), glm::radians(89.0f));
      cameraChanged = true;
    }
  }

  m_LastMousePosition = mousePosition;
  m_WasLooking = looking;

  m_CameraDirection = glm::vec3(
      std::sin(m_CameraYaw) * std::cos(m_CameraPitch), std::sin(m_CameraPitch),
      -std::cos(m_CameraYaw) * std::cos(m_CameraPitch));

  const glm::vec3 right(std::cos(m_CameraYaw), 0.0f, std::sin(m_CameraYaw));
  constexpr glm::vec3 worldUp(0.0f, 1.0f, 0.0f);

  glm::vec3 movement(0.0f);
  if (input.IsKeyPressed(GLFW_KEY_W))
    movement += m_CameraDirection;
  if (input.IsKeyPressed(GLFW_KEY_S))
    movement -= m_CameraDirection;
  if (input.IsKeyPressed(GLFW_KEY_D))
    movement += right;
  if (input.IsKeyPressed(GLFW_KEY_A))
    movement -= right;
  if (input.IsKeyPressed(GLFW_KEY_E))
    movement += worldUp;
  if (input.IsKeyPressed(GLFW_KEY_Q))
    movement -= worldUp;

  const float movementLengthSquared = glm::dot(movement, movement);
  if (movementLengthSquared > 0.0f && deltaTime > 0.0f) {
    constexpr float movementSpeed = 3.0f;
    const bool fast = input.IsKeyPressed(GLFW_KEY_LEFT_SHIFT) ||
                      input.IsKeyPressed(GLFW_KEY_RIGHT_SHIFT);
    const float speed = movementSpeed * (fast ? 4.0f : 1.0f);
    m_CameraPosition +=
        movement / std::sqrt(movementLengthSquared) * speed * deltaTime;
    cameraChanged = true;
  }

  if (cameraChanged) {
    m_Frame = 0;
  }
}

void RTPTExperiment::OnRender(FrameContext &frame) {
  if (m_VolumeDirty) {
    // Keep the unit cuboid BLAS and transform it into the world-space volume.
    if (!m_Device->waitForIdle())
      throw std::runtime_error("Failed to wait for RTPT volume update");
    auto &cuboid = m_Instances.back();
    for (int axis = 0; axis < 3; ++axis) {
      cuboid.transform[axis * 4 + axis] = m_VolumeSize[axis];
      cuboid.transform[axis * 4 + 3] =
          m_VolumeOrigin[axis] - 0.5f * m_VolumeSize[axis];
    }
    frame.commandList->buildTopLevelAccelStruct(
        m_TLAS, m_Instances.data(), m_Instances.size(),
        nvrhi::rt::AccelStructBuildFlags::PreferFastTrace);
    m_VolumeDirty = false;
    m_Frame = 0;
  }
  if (m_AssetRegistry.materialsDirty_) {
    for (size_t i = 0; i < m_Materials.size(); ++i) {
      m_Materials[i] = ConvertToPathTracingMaterial(
          m_AssetRegistry.GetMaterial(m_MaterialSources[i]));
    }

    frame.commandList->writeBuffer(
        m_MaterialsBuffer, m_Materials.data(),
        sizeof(PathTracingMaterialGpu) * m_Materials.size());

    m_Frame = 0;
  }
  m_AssetRegistry.UpdateResourcesIfDirty();

  UniformBuffer uniformData{};
  uniformData.frame = m_Frame;
  uniformData.seed = m_Seed;
  uniformData.cameraPosition[0] = m_CameraPosition.x;
  uniformData.cameraPosition[1] = m_CameraPosition.y;
  uniformData.cameraPosition[2] = m_CameraPosition.z;
  uniformData.lightSourceCount = static_cast<int>(m_LightSources.size());
  uniformData.showUvs = m_ShowUvs;
  uniformData.tanHalfFovY = std::tan(glm::radians(45.0f));
  uniformData.cameraDirection[0] = m_CameraDirection.x;
  uniformData.cameraDirection[1] = m_CameraDirection.y;
  uniformData.cameraDirection[2] = m_CameraDirection.z;
  uniformData.useCosineWeightedSampling = m_UseCosineWeightedSampling ? 1 : 0;
  uniformData.enableNEE = m_EnableNEE ? 1 : 0;
  uniformData.amountBounces = m_AmountBounces;
  frame.commandList->writeBuffer(m_UniformBuffer, &uniformData,
                                 sizeof(uniformData));

  HomogeneousMedium mediumData{};
  mediumData.sigmaS = m_ScatteringCoefficient;
  mediumData.sigmaA = m_AbsorptionCoefficient;
  mediumData.g = m_PhaseFunctionG;
  mediumData.volumeMin = m_VolumeOrigin;
  mediumData.volumeMax = m_VolumeOrigin + m_VolumeSize;
  frame.commandList->writeBuffer(m_MediumBuffer, &mediumData,
                                 sizeof(mediumData));

  const auto &backbuffer = frame.backbuffer->getDesc();
  if (!m_Output || m_Output->getDesc().width != backbuffer.width ||
      m_Output->getDesc().height != backbuffer.height ||
      m_Output->getDesc().format != backbuffer.format) {
    CreateOutput(backbuffer.width, backbuffer.height, backbuffer.format);
  }

  nvrhi::rt::State state{};
  state.setShaderTable(m_ShaderTable).addBindingSet(m_RayTracingBindingSet);
  state.addBindingSet(m_AssetRegistry.GetBindlessTextureDescriptorTable());
  frame.commandList->setRayTracingState(state);
  frame.commandList->dispatchRays(
      nvrhi::rt::DispatchRaysArguments().setDimensions(backbuffer.width,
                                                       backbuffer.height));
  frame.commandList->copyTexture(frame.backbuffer, nvrhi::TextureSlice(),
                                 m_Output, nvrhi::TextureSlice());

  m_Frame++;
}

void RTPTExperiment::OnUiRender(FrameContext &frame) {
  ImGui::Begin("RTPT Experiment");
  ImGui::Text("%.1f FPS", ImGui::GetIO().Framerate);
  ImGui::SliderInt("Seed", &m_Seed, 0, 10);

  if (ImGui::Checkbox("Show UVs", &m_ShowUvs)) {
    m_Frame = 0;
  }

  if (ImGui::Checkbox("Use Cosine Weighted Sampling",
                      &m_UseCosineWeightedSampling)) {
    m_Frame = 0;
  }

  if (ImGui::Checkbox("Enable NEE", &m_EnableNEE)) {
    m_Frame = 0;
  }

  if (ImGui::SliderInt("Amount Bounces", &m_AmountBounces, 1, 10)) {
    m_Frame = 0;
  }

  ImGui::Text("Medium Properties");

  bool volumeChanged =
      ImGui::SliderFloat3("Volume origin", &m_VolumeOrigin.x, -10.0f, 10.0f,
                          "%.2f", ImGuiSliderFlags_AlwaysClamp);
  volumeChanged |=
      ImGui::SliderFloat3("Volume size", &m_VolumeSize.x, 0.01f, 20.0f, "%.2f",
                          ImGuiSliderFlags_AlwaysClamp);
  if (volumeChanged) {
    m_VolumeDirty = true;
    m_Frame = 0;
  }
  ImGui::TextDisabled(
      "Origin is the minimum corner; size sets the XYZ bounds.");

  if (ImGui::SliderFloat3("Scattering Coefficient", &m_ScatteringCoefficient.x,
                          0.0f, 10.0f)) {
    m_Frame = 0;
  }

  if (ImGui::SliderFloat("Absorption Coefficient", &m_AbsorptionCoefficient.x,
                         0.0f, 10.0f)) {
    m_AbsorptionCoefficient.y = m_AbsorptionCoefficient.x;
    m_AbsorptionCoefficient.z = m_AbsorptionCoefficient.x;
    m_Frame = 0;
  }

  if (ImGui::SliderFloat("Phase Function G", &m_PhaseFunctionG, -1.0f, 1.0f)) {
    m_Frame = 0;
  }

  if (ImGui::Button("Reset Accumulation")) {
    m_Frame = 0;
  }

  ImGui::Text("Material Editor");
  const std::span<const Iskra::Material> materials =
      m_AssetRegistry.GetMaterials();

  for (uint32_t index = 0; index < materials.size(); ++index) {
    const MaterialHandle handle(index);
    Material edited = materials[index];
    bool changed = false;

    ImGui::PushID(index);

    changed |= ImGui::ColorEdit4("Base color", &edited.baseColorFactor.x);

    changed |=
        ImGui::SliderFloat("Metallic", &edited.metallicFactor, 0.0f, 1.0f);

    changed |=
        ImGui::SliderFloat("Roughness", &edited.roughnessFactor, 0.0f, 1.0f);

    changed |= ImGui::SliderFloat("Transmission", &edited.transmissionFactor,
                                  0.0f, 1.0f);

    changed |=
        ImGui::DragFloat("IOR", &edited.indexOfRefraction, 0.01f, 1.0f, 3.0f);

    changed |= ImGui::ColorEdit3("Emission", &edited.emissiveFactor.x);

    if (changed) {
      m_AssetRegistry.UpdateMaterial(handle, edited);
      m_AssetRegistry.materialsDirty_ = true;
      m_Frame = 0;
    }

    ImGui::PopID();
  }
  ImGui::End();
}

void RTPTExperiment::OnDestroy() {
  m_AssetRegistry.Shutdown();
  m_RayTracingBindingSet = nullptr;
  m_Output = nullptr;
  m_ShaderTable = nullptr;
  m_Pipeline = nullptr;
  m_RayTracingBindingLayout = nullptr;
  m_MaterialSampler = nullptr;
  m_TLAS = nullptr;
  m_TriangleBLASes.clear();
  m_TriangleInstancesBuffer = nullptr;
  m_MaterialsBuffer = nullptr;
  m_IndicesBuffer = nullptr;
  m_VerticesBuffer = nullptr;
  m_SphereBLAS = nullptr;
  m_CuboidBLAS = nullptr;
  m_SpheresBuffer = nullptr;
  m_AabbsBuffer = nullptr;
}

void RTPTExperiment::OnResize(int width, int height) {
  m_RayTracingBindingSet = nullptr;
  m_Output = nullptr;
  m_Frame = 0;
}

std::string_view RTPTExperiment::GetName() const {
  return "Real-Time Path Tracing";
}
}  // namespace Iskra::RTPT
