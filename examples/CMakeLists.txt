# Helper: define one render example with generated shader headers as deps.
function(add_render_example target main_src)
    add_executable(${target} ${main_src} ${ARGN})
    target_link_libraries(${target} PRIVATE example_common myEngine globalConfig)
    add_dependencies(${target} myEngine)
endfunction()

add_subdirectory(simplest)
add_subdirectory(multi-lighting)
add_subdirectory(offscreen)
add_subdirectory(gbuffer)
add_subdirectory(particle)
add_subdirectory(raw2rgb)
add_subdirectory(geometryshader)
# Extended examples (migrated from Sascha Willems' Vulkan Examples).  The
# conditional guard keeps an incomplete checkout configurable while the example
# directories are being populated; add the directory once its CMakeLists exists.
foreach(example tessellation deferred terraintessellation gltfloading gltfscenerendering multithreading
                texture texturecubemap texturearray parallaxmapping texture3d subpasses stencil model_loading oit
                skeletal_animation scene_graph heightmap_terrain csm hdr bloom gamma shadow_mapping point_shadow ssao
                compute_shader physically_based_bloom area_lights text_rendering breakout
                occlusion_query pipeline_statistics instancing model_formats mmd2obj
                raytracing_basic raytracing_shadows raytracing_callable raytracing_sbtdata raytracing_reflections ray_query compute_raytracing)
    # text_rendering and breakout are the only examples that include FontAtlas.h;
    # both call FontAtlas::load() at startup.  Without FreeType the extension
    # library ships a throwing stub, so skip them instead of failing at runtime.
    if((example STREQUAL "text_rendering" OR example STREQUAL "breakout") AND NOT RENDER_DEMO_HAS_FREETYPE)
        message(STATUS "skipping examples/${example}: FreeType not found")
        continue()
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${example}/CMakeLists.txt")
        add_subdirectory(${example})
    endif()
endforeach()
