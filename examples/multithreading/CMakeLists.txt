vulkan_compile_shader(INFILE shader/cube.vert OUTFILE shader/cube_vert.hpp NAMESPACE "shader")
vulkan_compile_shader(INFILE shader/cube.frag OUTFILE shader/cube_frag.hpp NAMESPACE "shader")

add_render_example(multithreading multithreading.cpp
    shader/cube_vert.hpp shader/cube_frag.hpp)
add_render_test(multithreading LABELS "smoke;gpu")
