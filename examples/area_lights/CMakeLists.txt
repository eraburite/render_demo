vulkan_compile_shader(INFILE shader/plane.vert OUTFILE shader/plane_vert.hpp NAMESPACE "shader")
vulkan_compile_shader(INFILE shader/plane.frag OUTFILE shader/plane_frag.hpp NAMESPACE "shader")
vulkan_compile_shader(INFILE shader/light.vert OUTFILE shader/light_vert.hpp NAMESPACE "shader")
vulkan_compile_shader(INFILE shader/light.frag OUTFILE shader/light_frag.hpp NAMESPACE "shader")

add_render_example(area_lights area_lights.cpp
    shader/plane_vert.hpp shader/plane_frag.hpp
    shader/light_vert.hpp shader/light_frag.hpp)
add_render_test(area_lights LABELS "smoke;gpu")
