// Matches assets/MaterialData.h; structured buffers use tightly packed fields.
struct Material {
 float4 baseColorFactor;
 float3 emissiveFactor;
 float metallicFactor;
 float roughnessFactor;
 float transmissionFactor;
 float indexOfRefraction;
 float volumeThickness;
 float attenuationDistance;
 float3 attenuationColor;
 int baseColorTextureIndex;
 int metallicRoughnessTextureIndex;
 int normalTextureIndex;
 int occlusionTextureIndex;
 int emissiveTextureIndex;
 int volumeThicknessTextureIndex;
 float2 padding;
};
StructuredBuffer<Material> materials : register(t7);
