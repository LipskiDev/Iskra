// @stages lib

#include "Random.hlsl"

RaytracingAccelerationStructure g_accel : register(t0);
RWTexture2D<float4> g_output : register(u0);
RWTexture2D<float4> g_accumulationTexture : register(u1);

struct ShadowRayPayload
{
  bool occluded;
};

static const uint HIT_MISS = 0;
static const uint HIT_SURFACE = 1;
static const uint HIT_BOUNDARY = 2;

struct HitPayload
{
  uint type;
  float distance;

  float3 normal;
  float2 uv;
  uint materialIndex;
  uint lightIndex;
  uint randomKey;
};

struct PathState
{
  float3 throughput;
  float3 radiance;

  float3 nextOrigin;
  float3 nextDirection;

  uint bounceCount;
  uint randomState;
  bool terminated;
  float previousBSDFPdf;
  bool isInMedium;
};

struct Sphere
{
  float3 center;
  float radius;
  uint materialIndex;
  uint lightIndex;
  uint2 padding;
};

struct RTVertex
{
  float3 position;
  float3 normal;
  float2 uv;
};

struct TriangleInstanceData
{
  uint vertexOffset;
  uint indexOffset;
  uint materialIndex;
  uint lightIndexBase;
};

static const uint MATERIAL_LAMBERTIAN = 0;
static const uint MATERIAL_METAL = 1;
static const uint MATERIAL_DIELECTRIC = 2;
static const uint MATERIAL_EMISSIVE = 3;


struct Material
{
  float3 baseColor;
  float metallic;

  float3 emission;
  float roughness;

  float transmission;
  float ior;
  float volumeThickness;
  float attenuationDistance;

  float3 attenuationColor;
  uint baseColorTextureIndex;

  uint metallicRoughnessTextureIndex;
  uint normalTextureIndex;
  uint volumeThicknessTextureIndex;
  uint padding0;
};

static const uint LIGHT_SOURCE_TYPE_SPHERE = 0;
static const uint LIGHT_SOURCE_TYPE_TRIANGLE = 1;
static const uint LIGHT_SOURCE_TYPE_POINT_LIGHT = 2;
static const uint LIGHT_SOURCE_TYPE_SPOT_LIGHT = 3;

struct LightSourceEntry
{
  float3 emission;
  uint type;
  float4 data0;
  float4 data1;
  float4 data2;
  float4 data3;
};

Texture2D<float4> textures[] : register(t0, space2);
SamplerState samplerState : register(s0);

struct SphereAttributes
{
  float3 normal;
};

struct CuboidAttributes
{
  float3 normal;
};

struct UniformBuffer
{
  float3 cameraPosition;
  float tanHalfFovY;
  float3 cameraDirection;
  int frame;
  int seed;
  int showUvs;
  int useCosineWeightedSampling;
  int lightSourceCount;
  int enableNEE;
  int amountBounces;
  int2 padding;
};

struct HomogeneousMedium
{
  float3 sigmaA;
  float g;
  float3 sigmaS;
  int padding;
  float3 volumeMin;
  float padding1;
  float3 volumeMax;
  float padding2;
};


StructuredBuffer<Sphere> spheres : register(t1);
StructuredBuffer<RTVertex> vertices : register(t2);
StructuredBuffer<uint> indices : register(t3);
StructuredBuffer<Material> materials : register(t4);
StructuredBuffer<TriangleInstanceData> triangleInstances : register(t5);
StructuredBuffer<LightSourceEntry> lightSources : register(t6);
ConstantBuffer<UniformBuffer> uniformBuffer : register(b0);
ConstantBuffer<HomogeneousMedium> mediumBuffer : register(b1);

float3 LinearToSRGB(float3 linearColor)
{
  linearColor = max(linearColor, 0.0f);
  float3 low = 12.92f * linearColor;
  float3 high = 1.055f * pow(linearColor, 1.0f / 2.4f) - 0.055f;
  return float3(
    linearColor.x <= 0.0031308f ? low.x : high.x,
    linearColor.y <= 0.0031308f ? low.y : high.y,
    linearColor.z <= 0.0031308f ? low.z : high.z);
}

void ShadeSurface(inout PathState path, Material material, float3 position,
                  float3 outwardNormal, float2 uv, uint randomKey, uint lightIndex,
                  float3 incomingOrigin, float3 incomingDirection);

[shader("raygeneration")]
void RayGen()
{
  float2 launchIndex = DispatchRaysIndex().xy;
  float2 launchDims = DispatchRaysDimensions().xy;

  uint seed = xxhash32(uint3(uint2(launchIndex.xy), uniformBuffer.frame));

  float2 jitter = float2(0.0f, 0.0f);
  if (uniformBuffer.frame != 0)
  {
    jitter.x = Random(seed) - 0.5f;
    jitter.y = Random(seed + 1) - 0.5f;
  }

  float2 pixel = float2(launchIndex) + jitter + 0.5;
  float2 ndc = pixel / float2(launchDims) * 2.0 - 1.0;
  ndc.y *= -1.0;

  float aspect = float(launchDims.x) / float(launchDims.y);

  float3 forward = normalize(uniformBuffer.cameraDirection);
  float3 right = normalize(cross(forward, float3(0.0, 1.0, 0.0)));
  float3 up = normalize(cross(right, forward));

  RayDesc ray;
  ray.Origin = uniformBuffer.cameraPosition;
  ray.Direction = normalize(
              forward
              + right * ndc.x * aspect * uniformBuffer.tanHalfFovY
              + up * ndc.y * uniformBuffer.tanHalfFovY
  );
  ray.TMin = 0.001f;
  ray.TMax = 1000.0f;

  PathState path = (PathState) 0;
  path.throughput = float3(1.0f, 1.0f, 1.0f);
  path.randomState = seed;

  path.isInMedium = all(ray.Origin > mediumBuffer.volumeMin) && all(ray.Origin < mediumBuffer.volumeMax);

  uint maxBounces = uint(max(uniformBuffer.amountBounces, 1));

  uint maxSteps = maxBounces * 3u + 2u;
  // Boundary crossings preserve the previous BSDF vertex for emission MIS.
  float3 previousVertexOrigin = ray.Origin;

  for (uint step = 0; step < maxSteps && path.bounceCount < maxBounces; ++step)
  {
    // Find nearest surface or medium intersection
    // Closest hit shader will fill result

    HitPayload hit = (HitPayload) 0;
    hit.type = HIT_MISS;
    hit.distance = ray.TMax;

    TraceRay(g_accel,
            RAY_FLAG_NONE,
            0xFF,
            0, 1, 0,
            ray,
            hit);

    // Process travel
    // Absorption only:
    if (path.isInMedium)
    {
      path.throughput *= exp(-mediumBuffer.sigmaA * hit.distance);
    }

    // Scattering:

    if (hit.type == HIT_MISS)
    {
      float t = saturate(ray.Direction.y * 0.5f + 0.5f);
      float3 environment = lerp(
          float3(0.5, 0.7, 1.0),
        float3(0.3, 0.3, 0.5),
        t
      );

      path.radiance += path.throughput * environment;
      break;
    }

    float3 position
            = ray.Origin + ray.Direction * hit.distance;

    if (hit.type == HIT_BOUNDARY)
    {
      path.isInMedium = !path.isInMedium;

      ray.Origin = position + ray.Direction * 0.001f;
      continue;
    }

    ShadeSurface(
      path,
      materials[hit.materialIndex],
      position,
      hit.normal,
      hit.uv,
      hit.randomKey,
      hit.lightIndex,
      previousVertexOrigin,
      ray.Direction
    );

    if (path.terminated || !any(path.throughput > 0.0f))
      break;

    previousVertexOrigin = position;
    ray.Origin = path.nextOrigin;
    ray.Direction = normalize(path.nextDirection);

  }

  float4 currentColor = float4(path.radiance, 1.0f);
  float4 previousColor = g_accumulationTexture[launchIndex];

  float sampleCount = float(uniformBuffer.frame + 1);
  float4 newColor =
            previousColor + (currentColor - previousColor) / sampleCount;

  g_accumulationTexture[launchIndex] = newColor;
  float3 mappedColor = LinearToSRGB(newColor.rgb);
  g_output[launchIndex] = float4(mappedColor, 1.0f);
}

[shader("miss")]
void Miss(inout HitPayload hit)
{
  hit.type = HIT_MISS;
}

[shader("miss")]
void ShadowMiss(inout ShadowRayPayload payload)
{
  payload.occluded = false;
}

static const float RT_PI = 3.14159265358979323846f;

float NextRandom(inout uint state)
{
  state = Hash(state + 0x9e3779b9u);
  return float(state >> 8) * (1.0f / 16777216.0f);
}

// eta = etaTransmitted / etaIncident; directions point away from the hit.
float DielectricFresnel(float cosine, float eta)
{
  cosine = saturate(cosine);
  float sin2T = (1.0f - cosine * cosine) / (eta * eta);
  if (sin2T >= 1.0f)
    return 1.0f;
  float cosT = sqrt(max(0.0f, 1.0f - sin2T));
  float rp = (eta * cosine - cosT) / (eta * cosine + cosT);
  float rs = (cosine - eta * cosT) / (cosine + eta * cosT);
  return 0.5f * (rp * rp + rs * rs);
}

float3 MetalFresnel(float cosine, float3 f0)
{
  return f0 + (1.0f - f0) * pow(1.0f - saturate(cosine), 5.0f);
}

float PowerHeuristic(float a, float b)
{
  float scale = max(a, b);
  if (scale <= 0.0f)
    return 0.0f;
  a /= scale;
  b /= scale;
  return a * a / (a * a + b * b);
}

struct BSDFSample
{
  float3 direction;
  float3 weight; // f * abs(cos(theta)) / pdf, including delta probabilities.
  float pdf;
  bool delta;
};

struct MasterBSDF
{
  float3 baseColor;
  float metallic;
  float transmission;
  float volumeThickness;
  float attenuationDistance;
  float3 attenuationColor;
  float alpha;
  float eta;
  float3 normal;
  float ior;
  float anisotropy;
  float iridescence;
  bool smooth;
  bool cosineSampling;

  float3 ToWorld(float3 local)
  {
    float3 helper = abs(normal.z) < 0.999f ? float3(0, 0, 1) : float3(1, 0, 0);
    float3 tangent = normalize(cross(helper, normal));
    return local.x * tangent + local.y * cross(normal, tangent) + local.z * normal;
  }

  float Distribution(float nh)
  {
    float a2 = alpha * alpha;
    float d = (1.0f - nh * nh) + a2 * nh * nh;
    return a2 / (RT_PI * d * d);
  }

  float Lambda(float cosine)
  {
    float c2 = cosine * cosine;
    return 0.5f * (sqrt(1.0f + alpha * alpha * max(0.0f, 1.0f - c2) / max(c2, 1e-20f)) - 1.0f);
  }

  // Sample the GGX NDF: p(h) = D(h) * dot(normal, h).
  float3 SampleMicrofacet(float2 u)
  {
    float tan2Theta = alpha * alpha * u.x / (1.0f - u.x);
    float z = rsqrt(1.0f + tan2Theta);
    float r = sqrt(max(0.0f, 1.0f - z * z));
    float phi = 2.0f * RT_PI * u.y;
    return ToWorld(float3(r * cos(phi), r * sin(phi), z));
  }

  void Probabilities(float3 wo, out float diffuse, out float specular)
  {
    float f = DielectricFresnel(dot(normal, wo), eta);
    diffuse = (1.0f - metallic) * (1.0f - transmission) * (1.0f - f);
    specular = 1.0f - diffuse;
  }

  float ReflectionProbability(float oh)
  {
    float f = DielectricFresnel(oh, eta);
    float r = metallic + (1.0f - metallic) * f;
    float t = (1.0f - metallic) * transmission * (1.0f - f);
    return r / max(r + t, 1e-20f);
  }

  void Evaluate(float3 wo, float3 wi, out float3 f, out float pdf)
  {
    f = 0.0f;
    pdf = 0.0f;
    float no = dot(normal, wo);
    float ni = dot(normal, wi);
    if (no <= 0.0f || abs(ni) < 1e-7f)
      return;
    float pd, ps;
    Probabilities(wo, pd, ps);
    if (ni > 0.0f)
    {
      float fo = DielectricFresnel(no, eta);
      float fi = DielectricFresnel(ni, eta);
      f = (1.0f - metallic) * (1.0f - transmission) * baseColor
          * (1.0f - fo) * (1.0f - fi) / RT_PI;
      pdf = pd * (cosineSampling ? ni / RT_PI : 1.0f / (2.0f * RT_PI));
    }
    if (smooth)
      return; // Delta lobes are handled by Sample().
    bool reflection = ni > 0.0f;
    float3 hSum = reflection ? wo + wi : wo + eta * wi;
    if (dot(hSum, hSum) < 1e-20f)
      return;
    float3 h = normalize(hSum);
    h = dot(normal, h) < 0.0f ? -h : h;
    float oh = dot(wo, h);
    float ih = dot(wi, h);
    if (oh <= 0.0f || (reflection ? ih <= 0.0f : ih >= 0.0f))
      return;
    float nh = saturate(dot(normal, h));
    float d = Distribution(nh);
    float g = rcp(1.0f + Lambda(no) + Lambda(abs(ni)));
    float fresnel = DielectricFresnel(oh, eta);
    float pr = ReflectionProbability(oh);
    float hPdf = d * nh;
    if (reflection)
    {
      float3 fr = metallic * MetalFresnel(oh, baseColor) + (1.0f - metallic) * fresnel;
      f += fr * d * g / (4.0f * no * ni);
      pdf += ps * pr * hPdf / (4.0f * oh);
    }
    else
    {
      float denom = ih + oh / eta;
      denom *= denom;
      if (denom <= 1e-20f)
        return;
      float jacobian = abs(ih) / denom;
      f = (1.0f - metallic) * transmission * baseColor * (1.0f - fresnel)
          * d * g * abs(ih * oh / (ni * no * denom)) / (eta * eta);
      pdf = ps * (1.0f - pr) * hPdf * jacobian;
    }
  }

  BSDFSample Sample(float3 wo, inout uint state)
  {
    BSDFSample result = (BSDFSample) 0;
    float pd, ps;
    Probabilities(wo, pd, ps);
    float choice = NextRandom(state);
    float2 u;
    u.x = NextRandom(state);
    u.y = NextRandom(state);
    if (choice < pd)
    {
      float z = cosineSampling ? sqrt(u.x) : u.x;
      float r = sqrt(max(0.0f, 1.0f - z * z));
      float phi = 2.0f * RT_PI * u.y;
      result.direction = ToWorld(float3(r * cos(phi), r * sin(phi), z));
    }
    else
    {
      float3 h = smooth ? normal : SampleMicrofacet(u);
      float oh = dot(wo, h);
      if (oh <= 0.0f)
        return result;
      float pr = ReflectionProbability(oh);
      bool reflection = NextRandom(state) < pr;
      result.direction = reflection ? reflect(-wo, h) : refract(-wo, h, rcp(eta));
      float ni = dot(normal, result.direction);
      if (reflection ? ni <= 0.0f : ni >= 0.0f)
        return (BSDFSample) 0;
      if (smooth)
      {
        float fresnel = DielectricFresnel(oh, eta);
        result.delta = true;
        result.pdf = ps * (reflection ? pr : 1.0f - pr);
        if (result.pdf <= 0.0f)
          return (BSDFSample) 0;
        result.weight = reflection
            ? (metallic * MetalFresnel(oh, baseColor) + (1.0f - metallic) * fresnel) / result.pdf
            : (1.0f - metallic) * transmission * baseColor * (1.0f - fresnel)
              / (eta * eta * result.pdf);
        return result;
      }
    }
    float3 f;
    Evaluate(wo, result.direction, f, result.pdf);
    if (result.pdf > 0.0f)
      result.weight = f * abs(dot(normal, result.direction)) / result.pdf;
    return result;
  }
};

float AreaLightPdf(LightSourceEntry light, float3 origin, float3 lightPoint)
{
  float3 delta = lightPoint - origin;
  float distance2 = dot(delta, delta);
  if (distance2 <= 1e-12f)
    return 0.0f;
  float3 lightNormal;
  float area;
  if (light.type == LIGHT_SOURCE_TYPE_SPHERE)
  {
    lightNormal = normalize(lightPoint - light.data0.xyz);
    area = 4.0f * RT_PI * light.data0.w * light.data0.w;
  }
  else
  {
    float3 edges = cross(light.data1.xyz - light.data0.xyz, light.data2.xyz - light.data0.xyz);
    float twiceArea = length(edges);
    if (twiceArea <= 1e-12f)
      return 0.0f;
    lightNormal = edges / twiceArea;
    area = 0.5f * twiceArea;
  }
  // Match two-sided emission at surface hits.
  float cosine = abs(dot(lightNormal, -delta * rsqrt(distance2)));
  if (area <= 0.0f || cosine <= 1e-7f)
    return 0.0f;
  return distance2 / (area * cosine * float(uniformBuffer.lightSourceCount));
}

float EmissionMISWeight(PathState path, float3 incomingOrigin, float3 position, uint lightIndex)
{
  if (uniformBuffer.enableNEE == 0 || path.previousBSDFPdf <= 0.0f)
    return 1.0f;
  if (lightIndex >= uint(uniformBuffer.lightSourceCount))
    return 1.0f;
  LightSourceEntry light = lightSources[lightIndex];
  return PowerHeuristic(path.previousBSDFPdf,
                        AreaLightPdf(light, incomingOrigin, position));
}

void EstimateDirect(inout PathState path, MasterBSDF bsdf, float3 wo, float3 position)
{
  uint count = uint(uniformBuffer.lightSourceCount);
  if (uniformBuffer.enableNEE == 0 || count == 0)
    return;
  uint index = min(uint(NextRandom(path.randomState) * count), count - 1);
  LightSourceEntry light = lightSources[index];
  float3 lightPoint = light.data0.xyz;
  bool areaLight = light.type == LIGHT_SOURCE_TYPE_SPHERE || light.type == LIGHT_SOURCE_TYPE_TRIANGLE;
  if (light.type == LIGHT_SOURCE_TYPE_SPHERE)
  {
    float z = 1.0f - 2.0f * NextRandom(path.randomState);
    float phi = 2.0f * RT_PI * NextRandom(path.randomState);
    float r = sqrt(max(0.0f, 1.0f - z * z));
    lightPoint += light.data0.w * float3(r * cos(phi), r * sin(phi), z);
  }
  else if (light.type == LIGHT_SOURCE_TYPE_TRIANGLE)
  {
    float root = sqrt(NextRandom(path.randomState));
    float v = NextRandom(path.randomState);
    lightPoint = (1.0f - root) * light.data0.xyz
                 + root * (1.0f - v) * light.data1.xyz + root * v * light.data2.xyz;
  }
  float3 toLight = lightPoint - position;
  float distance2 = dot(toLight, toLight);
  if (distance2 <= 1e-8f)
    return;
  float distance = sqrt(distance2);
  float3 wi = toLight / distance;
  float3 f;
  float bsdfPdf;
  bsdf.Evaluate(wo, wi, f, bsdfPdf);
  if (!any(f > 0.0f))
    return;
  float lightPdf = 1.0f / float(count);
  float3 incident = light.emission;
  float mis = 1.0f;
  if (areaLight)
  {
    lightPdf = AreaLightPdf(light, position, lightPoint);
    if (lightPdf <= 0.0f)
      return;
    // At the last vertex, there is no competing BSDF continuation.
    if (path.bounceCount < uint(uniformBuffer.amountBounces))
      mis = PowerHeuristic(lightPdf, bsdfPdf);
  }
  else
  {
    float range = light.data0.w;
    if (range > 0.0f && distance >= range)
      return;
    float fade = range > 0.0f ? saturate(1.0f - pow(distance / range, 4.0f)) : 1.0f;
    incident *= fade * fade / distance2;
    if (light.type == LIGHT_SOURCE_TYPE_SPOT_LIGHT)
    {
      float cosine = dot(-wi, normalize(light.data1.xyz));
      float inner = light.data2.x;
      float outer = light.data2.y;
      float spot = inner > outer ? saturate((cosine - outer) / (inner - outer)) : (cosine >= outer ? 1.0f : 0.0f);
      incident *= spot;
    }
  }
  float side = dot(wi, bsdf.normal) >= 0.0f ? 1.0f : -1.0f;
  RayDesc shadow;
  shadow.Origin = position + bsdf.normal * (side * 0.001f);
  float3 shadowDelta = lightPoint - shadow.Origin;
  float shadowDistance = length(shadowDelta);
  if (shadowDistance <= 0.002f)
    return;
  shadow.Direction = shadowDelta / shadowDistance;
  shadow.TMin = 0.001f;
  shadow.TMax = shadowDistance - 0.001f;
  ShadowRayPayload visibility;
  visibility.occluded = true;
  TraceRay(g_accel, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER,
           0xFD, 0, 1, 1, shadow, visibility);
  if (!visibility.occluded)
    path.radiance += path.throughput * f * incident * abs(dot(bsdf.normal, wi)) * mis / lightPdf;
}

void ShadeSurface(inout PathState path, Material material, float3 position,
                  float3 outwardNormal, float2 uv, uint randomKey, uint lightIndex, float3 incomingOrigin, float3 incomingDirection)
{
  float3 normal = normalize(outwardNormal);
  float3 wo = -normalize(incomingDirection);
  bool frontFace = dot(wo, normal) > 0.0f;
  normal = frontFace ? normal : -normal;
  path.bounceCount += 1;
  // Evaluate the material before direct lighting and bounce sampling.
  float3 baseColor = material.baseColor;
  if (material.baseColorTextureIndex != 0xFFFFFFFF)
  {
    float4 textureColor = textures[material.baseColorTextureIndex].SampleLevel(samplerState, uv, 0);
    // Base-color textures use RGBA8_UNORM; decode sRGB before lighting.
    float3 low = textureColor.rgb / 12.92f;
    float3 high = pow((textureColor.rgb + 0.055f) / 1.055f, 2.4f);
    baseColor *= float3(
      textureColor.r <= 0.04045f ? low.r : high.r,
      textureColor.g <= 0.04045f ? low.g : high.g,
      textureColor.b <= 0.04045f ? low.b : high.b);
  }

  float roughness = material.roughness;
  float metallic = material.metallic;
  if (material.metallicRoughnessTextureIndex != 0xFFFFFFFF)
  {
    float4 textureColor = textures[material.metallicRoughnessTextureIndex].SampleLevel(samplerState, uv, 0);
    roughness *= textureColor.g;
    metallic *= textureColor.b;
  }

  if (any(material.emission > 0.0f))
    path.radiance += path.throughput * material.emission * EmissionMISWeight(path, incomingOrigin, position, lightIndex);

  MasterBSDF bsdf;
  bsdf.baseColor = saturate(baseColor);
  bsdf.metallic = saturate(metallic);
  bsdf.transmission = saturate(material.transmission);
  bsdf.smooth = roughness <= 0.001f;
  bsdf.alpha = max(saturate(roughness) * saturate(roughness), 0.001f);
  float ior = max(material.ior, 1.0001f);
  bsdf.eta = frontFace ? ior : rcp(ior);
  bsdf.normal = normal;
  bsdf.cosineSampling = uniformBuffer.useCosineWeightedSampling != 0;

  EstimateDirect(path, bsdf, wo, position);
  BSDFSample sample = bsdf.Sample(wo, path.randomState);
  if (sample.pdf <= 0.0f || !all(isfinite(sample.weight)) || !any(sample.weight > 0.0f))
  {
    path.terminated = true;
    return;
  }
  path.throughput *= sample.weight;
  path.previousBSDFPdf = sample.delta ? 0.0f : sample.pdf;
  path.nextDirection = normalize(sample.direction);
  float side = dot(path.nextDirection, normal) >= 0.0f ? 1.0f : -1.0f;
  path.nextOrigin = position + normal * (side * 0.001f);
  path.randomState = xxhash32(uint3(path.randomState, path.bounceCount, randomKey));
}

[shader("closesthit")]
void SphereClosestHit(inout HitPayload hit, in SphereAttributes attributes)
{
  Sphere sphere = spheres[PrimitiveIndex()];

  hit.type = HIT_SURFACE;
  hit.distance = RayTCurrent();

  hit.normal = normalize(mul(attributes.normal, (float3x3) WorldToObject3x4()));

  hit.uv = float2(0, 0);
  hit.materialIndex = sphere.materialIndex;
  hit.lightIndex = sphere.lightIndex;
  hit.randomKey = PrimitiveIndex();

}

[shader("closesthit")]
void TriangleClosestHit(
    inout HitPayload hit,
    in BuiltInTriangleIntersectionAttributes attributes)
{
  TriangleInstanceData instance = triangleInstances[InstanceID()];

  uint triangleIndex = instance.indexOffset + PrimitiveIndex() * 3;
  uint i0 = instance.vertexOffset + indices[triangleIndex];
  uint i1 = instance.vertexOffset + indices[triangleIndex + 1];
  uint i2 = instance.vertexOffset + indices[triangleIndex + 2];

  float3 bary = float3(
        1.0f - attributes.barycentrics.x - attributes.barycentrics.y,
        attributes.barycentrics.x,
        attributes.barycentrics.y
    );

  float3 objectNormal =
        vertices[i0].normal * bary.x +
        vertices[i1].normal * bary.y +
        vertices[i2].normal * bary.z;

  hit.type = HIT_SURFACE;
  hit.distance = RayTCurrent();
  hit.normal = normalize(
        mul(objectNormal, (float3x3) WorldToObject3x4())
    );

  hit.uv =
        vertices[i0].uv * bary.x +
        vertices[i1].uv * bary.y +
        vertices[i2].uv * bary.z;

  hit.materialIndex = instance.materialIndex;
  hit.lightIndex = instance.lightIndexBase == 0xFFFFFFFFu
        ? 0xFFFFFFFFu
        : instance.lightIndexBase + PrimitiveIndex();

  hit.randomKey = PrimitiveIndex() ^ (InstanceID() * 0x9e3779b9u);
}

[shader("closesthit")]
void CuboidClosestHit(
    inout HitPayload hit,
    in CuboidAttributes attributes)
{
  hit.type = HIT_BOUNDARY;
  hit.distance = RayTCurrent();
}

[shader("intersection")]
void SphereIntersection()
{
  Sphere sphere = spheres[PrimitiveIndex()];


  float3 origin = ObjectRayOrigin() - sphere.center;
  float3 direction = ObjectRayDirection();

  float a = dot(direction, direction);
  float halfB = dot(origin, direction);
  float c = dot(origin, origin) - sphere.radius * sphere.radius;
  float discriminant = halfB * halfB - a * c;

  if (discriminant < 0.0)
  {
    return;
  }
  float root = sqrt(discriminant);
  float nearT = (-halfB - root) / a;
  float farT = (-halfB + root) / a;

  SphereAttributes attributes;

  if (nearT >= RayTMin() && nearT <= RayTCurrent())
  {
    attributes.normal = normalize((origin + nearT * direction) / sphere.radius);

    if (ReportHit(nearT, 0u, attributes))
    {
      return;
    }
  }

  if (farT >= RayTMin() && farT <= RayTCurrent())
  {
    attributes.normal = normalize((origin + farT * direction) / sphere.radius);
    ReportHit(farT, 0u, attributes);

  }

}

[shader("intersection")]
void CuboidIntersection()
{
  // Match the local BLAS AABB. The TLAS instance applies volume origin/size.
  float3 minBound = float3(0.5f, 0.5f, 0.5f);
  float3 maxBound = float3(1.5f, 1.5f, 1.5f);
  float3 origin = ObjectRayOrigin();
  float3 direction = ObjectRayDirection();
  float3 invDir = 1.0f / direction;
  float3 tMin = (minBound - origin) * invDir;
  float3 tMax = (maxBound - origin) * invDir;
  float3 t1 = min(tMin, tMax);
  float3 t2 = max(tMin, tMax);
  float nearT = max(max(t1.x, t1.y), t1.z);
  float farT = min(min(t2.x, t2.y), t2.z);
  if (nearT > farT || farT < RayTMin() || nearT > RayTCurrent())
    return;

  CuboidAttributes attributes;
  attributes.normal = float3(0.0f, 0.0f, 0.0f);

  if (nearT >= RayTMin() && nearT <= RayTCurrent())
  {
    if (ReportHit(nearT, 0u, attributes))
      return;
  }
  if (farT >= RayTMin() && farT <= RayTCurrent())
    ReportHit(farT, 0u, attributes);
}
