vulkan_compile_shader(INFILE shader/scene.vert OUTFILE shader/scene_vert.hpp NAMESPACE "shader")
vulkan_compile_shader(INFILE shader/scene.frag OUTFILE shader/scene_frag.hpp NAMESPACE "shader")

add_render_example(occlusion_query occlusion_query.cpp
    shader/scene_vert.hpp shader/scene_frag.hpp)
add_render_test(occlusion_query LABELS "smoke;gpu")
