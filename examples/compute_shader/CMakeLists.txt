vulkan_compile_shader(INFILE shader/compute.comp OUTFILE shader/compute_comp.hpp NAMESPACE "shader")
vulkan_compile_shader(INFILE shader/screen.vert OUTFILE shader/screen_vert.hpp NAMESPACE "shader")
vulkan_compile_shader(INFILE shader/screen.frag OUTFILE shader/screen_frag.hpp NAMESPACE "shader")

add_render_example(compute_shader compute_shader.cpp
    shader/compute_comp.hpp shader/screen_vert.hpp shader/screen_frag.hpp)
add_render_test(compute_shader LABELS "smoke;gpu")
add_render_golden_test(compute_shader FRAMES 3 ARGS --width 320 --height 240 --size 260 --fixed-dt 0.016 --tolerance 2 LABELS "gpu")
