vulkan_compile_shader(INFILE shader/scene.vert OUTFILE shader/scene_vert.hpp NAMESPACE "shader")
vulkan_compile_shader(INFILE shader/scene.frag OUTFILE shader/scene_frag.hpp NAMESPACE "shader")

add_render_example(scene_graph scene_graph.cpp
    shader/scene_vert.hpp shader/scene_frag.hpp)
add_render_test(scene_graph LABELS "smoke;gpu")
