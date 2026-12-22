vulkan_compile_shader(INFILE shader/raymarch.comp OUTFILE shader/raymarch_comp.hpp NAMESPACE "shader")

add_render_example(compute_raytracing compute_raytracing.cpp
    shader/raymarch_comp.hpp)
add_render_test(compute_raytracing LABELS "smoke;gpu")
