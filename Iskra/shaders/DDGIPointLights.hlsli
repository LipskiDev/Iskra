// Shared by raster shading and probe ray hits.
float3 PointLightIrradiance(float3 position, float3 normal)
{
  float3 result = 0.0f;
  for (uint i = 0; i < 8; ++i)
  {
    float range = pointPositionRange[i].w;
    if (range <= 0.0f) continue;
    float3 delta = pointPositionRange[i].xyz - position;
    float distanceSquared = dot(delta, delta);
    float distance = sqrt(distanceSquared);
    if (distance >= range || distance <= 0.002f) continue;
    float3 L = delta / distance;
    float cosine = saturate(dot(normal, L));
    if (cosine <= 0.0f) continue;
    RayDesc ray;
    ray.Origin = position + normal * 0.001f;
    ray.Direction = L;
    ray.TMin = 0.001f;
    ray.TMax = distance - 0.001f;
    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> query;
    query.TraceRayInline(scene, RAY_FLAG_NONE, 0xff, ray);
    while (query.Proceed()) {}
    if (query.CommittedStatus() == COMMITTED_NOTHING)
    {
      float d = distanceSquared / (range * range);
      float fade = saturate(1.0f - d * d);
      result += pointEmission[i].rgb * (fade * fade / max(distanceSquared, 1e-6f)) * cosine;
    }
  }
  return result;
}
