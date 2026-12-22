vulkan_compile_shader(INFILE shader/terrain.vert OUTFILE shader/terrain_vert.hpp NAMESPACE "shader")
vulkan_compile_shader(INFILE shader/terrain.tesc OUTFILE shader/terrain_tesc.hpp NAMESPACE "shader")
vulkan_compile_shader(INFILE shader/terrain.tese OUTFILE shader/terrain_tese.hpp NAMESPACE "shader")
vulkan_compile_shader(INFILE shader/terrain.frag OUTFILE shader/terrain_frag.hpp NAMESPACE "shader")
vulkan_compile_shader(INFILE shader/skysphere.vert OUTFILE shader/skysphere_vert.hpp NAMESPACE "shader")
vulkan_compile_shader(INFILE shader/skysphere.frag OUTFILE shader/skysphere_frag.hpp NAMESPACE "shader")

add_render_example(terraintessellation terraintessellation.cpp
    shader/terrain_vert.hpp shader/terrain_tesc.hpp shader/terrain_tese.hpp shader/terrain_frag.hpp
    shader/skysphere_vert.hpp shader/skysphere_frag.hpp)
add_render_test(terraintessellation LABELS "smoke;gpu")
