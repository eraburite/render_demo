vulkan_compile_shader(INFILE shader/rawunpack.comp OUTFILE shader/rawunpack_comp.hpp NAMESPACE "shader")
vulkan_compile_shader(INFILE shader/raw2rgb_v2.comp OUTFILE shader/raw2rgb_v2_comp.hpp NAMESPACE "shader")
add_render_example(raw2rgb raw2rgb.cpp
    shader/rawunpack_comp.hpp shader/raw2rgb_v2_comp.hpp)
add_render_test(raw2rgb LABELS "smoke;gpu")
