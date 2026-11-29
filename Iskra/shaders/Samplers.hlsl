#include "Random.hlsl"

struct DiffuseBSDF
{
  float3 diffuse;
  float3 specular;
  float3 transmission;
  float metallic;
  float roughness;
  float3 emission;
  
  void Evaluate(in float3 incoming, in float3 outgoing, out float3 bsdf, out float pdf)
  {
    float cosIncoming = saturate(dot(float3(0.0f, 0.0f, 1.0f), incoming));
    float cosOutgoing = saturate(dot(float3(0.0f, 0.0f, 1.0f), outgoing));
    if (cosIncoming <= 0.0f || cosOutgoing <= 0.0f)
    {
      bsdf = float3(0.0f, 0.0f, 0.0f);
      pdf = 0.0f;
      return;
    }
    
    bsdf = diffuse / 3.14159265f; // Lambertian reflection
    pdf = cosOutgoing / 3.14159265f; // PDF for Lambertian reflection
  } 
  
  void Sample(in float3 incoming, in float3 randomSample, out float3 outgoing, out float3 bsdf, out float pdf)
  {
    float3 randomDirection = LambertianHemisphereDirection(float3(0.0f, 0.0f, 1.0f), xxhash32(uint3(randomSample.xy * 10000.0f, 0))); 
    outgoing = normalize(randomDirection);
    Evaluate(incoming, outgoing, bsdf, pdf);
  }
};
