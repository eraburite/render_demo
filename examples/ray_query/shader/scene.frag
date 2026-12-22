#version 460
#extension GL_EXT_ray_query : require

// Fragment-stage ray query over the same scene the rasteriser just drew.
// There is no SBT and no traceRayEXT: the acceleration structure is an ordinary
// descriptor, and the whole shadow test is one rayQueryEXT.  This is the shape
// the Vulkan-Samples `rayquery` reference uses, and the reason the framework
// needed an acceleration-structure component in its descriptor atlas (27.7).

layout(location = 0) in vec3 vWorldPosition;
layout(location = 1) in vec3 vWorldNormal;
layout(location = 2) in vec3 vAlbedo;

layout(location = 0) out vec4 outColor;

layout(set = 0, binding = 0) uniform accelerationStructureEXT topLevelAS;

layout(push_constant) uniform ShadowParams
{
    vec4 flags; // x = shadow rays enabled
} pc;

// Must match kLightDirection in ray_query.cpp (normalised at use, like the CPU).
const vec3 kLightDirection = vec3(0.95, 0.40, 0.25);

void main()
{
    const vec3 normal = normalize(vWorldNormal);
    const vec3 lightDirection = normalize(kLightDirection);

    float visibility = 1.0;
    if (pc.flags.x > 0.5) {
        // "Anything in the way" is the only question, so terminate on the first
        // hit and skip the candidate loop entirely.
        rayQueryEXT shadowQuery;
        rayQueryInitializeEXT(shadowQuery, topLevelAS,
                              gl_RayFlagsTerminateOnFirstHitEXT | gl_RayFlagsOpaqueEXT, 0xFF,
                              vWorldPosition + normal * 0.002, 0.001, lightDirection, 10000.0);
        while (rayQueryProceedEXT(shadowQuery)) {
        }
        if (rayQueryGetIntersectionTypeEXT(shadowQuery, true) != gl_RayQueryCommittedIntersectionNoneEXT) {
            visibility = 0.0;
        }
    }

    const float nDotL = max(dot(normal, lightDirection), 0.0);
    outColor = vec4(vAlbedo * (0.18 + 0.82 * nDotL * visibility), 1.0);
}
