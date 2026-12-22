# The vertex stage is an ordinary raster shader; the fragment stage opts into
# vulkan1.2 because GL_EXT_ray_query requires SPIR-V 1.4 (see DESIGN.md 27.5).
vulkan_compile_shader(INFILE shader/scene.vert OUTFILE shader/scene_vert.hpp NAMESPACE "shader")
vulkan_compile_shader(INFILE shader/scene.frag OUTFILE shader/scene_frag.hpp NAMESPACE "shader"
    TARGET_ENV "vulkan1.2")

add_render_example(ray_query ray_query.cpp
    shader/scene_vert.hpp
    shader/scene_frag.hpp)
add_render_test(ray_query LABELS "smoke;gpu;raytracing")
