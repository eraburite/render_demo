vulkan_compile_shader(INFILE shader/scene.vert OUTFILE shader/scene_vert.hpp NAMESPACE "shader")
vulkan_compile_shader(INFILE shader/scene.frag OUTFILE shader/scene_frag.hpp NAMESPACE "shader")
vulkan_compile_shader(INFILE shader/scene.tesc OUTFILE shader/scene_tesc.hpp NAMESPACE "shader")
vulkan_compile_shader(INFILE shader/scene.tese OUTFILE shader/scene_tese.hpp NAMESPACE "shader")

add_render_example(pipeline_statistics test39.cpp
    shader/scene_vert.hpp shader/scene_frag.hpp shader/scene_tesc.hpp shader/scene_tese.hpp)
