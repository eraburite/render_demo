vulkan_compile_shader(INFILE shader/model.vert OUTFILE shader/model_vert.hpp NAMESPACE "shader")
vulkan_compile_shader(INFILE shader/model.frag OUTFILE shader/model_frag.hpp NAMESPACE "shader")

add_render_example(model_formats model_formats.cpp
    shader/model_vert.hpp shader/model_frag.hpp)
add_render_test(model_formats LABELS "smoke;gpu")
