#version 460

// Hybrid raster/ray-query scene: the mesh is drawn by the ordinary graphics
// pipeline, while the fragment stage traces shadow rays through the TLAS
// descriptor (see scene.frag and DESIGN.md 27.7).

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;

struct InstanceRecord
{
    mat4 model;
    vec4 albedo;
};

layout(set = 0, binding = 1) readonly buffer InstanceRecords
{
    InstanceRecord records[];
} instances;

layout(set = 1, binding = 0) uniform CameraMatrixBlock
{
    mat4 view;
    mat4 proj;
} camera;

layout(location = 0) out vec3 vWorldPosition;
layout(location = 1) out vec3 vWorldNormal;
layout(location = 2) out vec3 vAlbedo;

void main()
{
    const mat4 model = instances.records[gl_InstanceIndex].model;
    const vec4 world = model * vec4(inPosition, 1.0);

    vWorldPosition = world.xyz;
    // The instance transforms are axis-aligned non-uniform scales, so normalising
    // mat3(model) * n keeps every cube face normal correct.
    vWorldNormal = normalize(mat3(model) * inNormal);
    vAlbedo = instances.records[gl_InstanceIndex].albedo.rgb;

    gl_Position = camera.proj * camera.view * world;
}
