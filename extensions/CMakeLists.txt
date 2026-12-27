# ---------------------------------------------------------------------------
# frameworkExtensions: optional capabilities layered on top of myEngine.
#
# Directory layout (a sibling of src/, see DESIGN.md 30):
#   interaction/ - platform-neutral input snapshot / camera model + controller,
#                 plus platform/GLFWwindow as the GLFW adapter (see DESIGN.md appendix A)
#   model/    - loader-neutral model data + registry + built-in format loaders
#   texture/  - stb_image / KTX 1.0 decoders
#   ui/       - Dear ImGui overlay, UIInputAdapter, FreeType glyph atlas
#   debug/    - PPM dump built on the core's ImageReadback
#   gameplay/ - pure-CPU 2D game helpers: collision geometry, particle pool,
#               deterministic Rng, tile-grid reader (see DESIGN.md 24.1)
#   mmd/      - saba_viewer 风格的模型显示能力：toon/描边/地面影/级联自阴影、
#               背景渐变与网格（见 DESIGN.md 附录 A 的 model_viewer（原 model_loading）记录）
#   raytracing/ - KHR ray tracing: capability probe, acceleration structures,
#                 shader binding table, pipeline (see DESIGN.md 31)
#
# Third-party dependency policy (DESIGN.md 30.2):
#   * zero third-party: ModelAsset / ModelLoader / PostProcess / Builder /
#     BinaryReader / FormatsCommon, PMX / PMD / XFile / VMD, SkeletonAnimator,
#     KtxLoader, ImageDump, and gameplay/* -- only Vulkan + GLM (already core
#     deps) + stdlib (gameplay uses GLM + stdlib only).
#   * header-only, supplied by tools/setup_external.ps1 into external/:
#     tinygltf + stb_image (GltfModelLoader), tiny_obj_loader (ObjModelLoader),
#     stb_image (TextureLoader).
#   * assimp: headers and a shared DLL installed by tools/setup_assimp.ps1; the
#     importer DLL is bound at run time via GetProcAddress, so there is no
#     link-time import.  A missing DLL only makes that loader report
#     "unavailable".
#   * FreeType: link-time static library used by extensions/ui/FontAtlas.cpp;
#     enabled by RENDER_DEMO_HAS_FREETYPE.  A missing library only skips
#     text_rendering and breakout (the two examples that load a font).
#
# One static library (not three) is intentional: GltfModelLoader.cpp is the
# single TU that defines STB_IMAGE_IMPLEMENTATION / TINYGLTF_IMPLEMENTATION for
# TextureLoader.cpp and ObjModelLoader.cpp, and BuiltinModelLoaders.cpp is the
# explicit link anchor that pulls every loader object into the registry.
# Splitting the library would break both mechanisms.
# ---------------------------------------------------------------------------

# ---- Dear ImGui (UIOverlay) ------------------------------------------------
# external/imgui is populated by tools/setup_external.ps1 (-Libraries imgui);
# the source is not tracked.  The overlay lives in extensions/ui/ so the
# examples never include imgui.h.
set(RENDER_DEMO_IMGUI_DIR "${CMAKE_SOURCE_DIR}/external/imgui")
if(NOT EXISTS "${RENDER_DEMO_IMGUI_DIR}/imgui.h")
    message(FATAL_ERROR
        "Dear ImGui not found under ${RENDER_DEMO_IMGUI_DIR}.\n"
        "Run: powershell -ExecutionPolicy Bypass -File tools/setup_external.ps1 -Libraries imgui")
endif()
set(RENDER_DEMO_IMGUI_SOURCES
    "${RENDER_DEMO_IMGUI_DIR}/imgui.cpp"
    "${RENDER_DEMO_IMGUI_DIR}/imgui_draw.cpp"
    "${RENDER_DEMO_IMGUI_DIR}/imgui_widgets.cpp")

vulkan_compile_shader(INFILE ui/shader/ui.vert OUTFILE ui/shader/ui_vert.hpp NAMESPACE "ui_shader")
vulkan_compile_shader(INFILE ui/shader/ui.frag OUTFILE ui/shader/ui_frag.hpp NAMESPACE "ui_shader")

# ---- MMD 渲染能力（extensions/mmd）的着色器 ---------------------------------
vulkan_compile_shader(INFILE mmd/shader/mmd.vert OUTFILE mmd/shader/mmd_vert.hpp NAMESPACE "mmd_shader")
vulkan_compile_shader(INFILE mmd/shader/mmd.frag OUTFILE mmd/shader/mmd_frag.hpp NAMESPACE "mmd_shader")
vulkan_compile_shader(INFILE mmd/shader/mmd_edge.vert OUTFILE mmd/shader/mmd_edge_vert.hpp NAMESPACE "mmd_shader")
vulkan_compile_shader(INFILE mmd/shader/mmd_edge.frag OUTFILE mmd/shader/mmd_edge_frag.hpp NAMESPACE "mmd_shader")
vulkan_compile_shader(INFILE mmd/shader/mmd_shadow.vert OUTFILE mmd/shader/mmd_shadow_vert.hpp NAMESPACE "mmd_shader")
vulkan_compile_shader(INFILE mmd/shader/mmd_shadow.geom OUTFILE mmd/shader/mmd_shadow_geom.hpp NAMESPACE "mmd_shader")
vulkan_compile_shader(INFILE mmd/shader/mmd_shadow.frag OUTFILE mmd/shader/mmd_shadow_frag.hpp NAMESPACE "mmd_shader")
vulkan_compile_shader(INFILE mmd/shader/mmd_ground_shadow.vert OUTFILE mmd/shader/mmd_ground_shadow_vert.hpp NAMESPACE "mmd_shader")
vulkan_compile_shader(INFILE mmd/shader/mmd_ground_shadow.frag OUTFILE mmd/shader/mmd_ground_shadow_frag.hpp NAMESPACE "mmd_shader")
vulkan_compile_shader(INFILE mmd/shader/mmd_bg.vert OUTFILE mmd/shader/mmd_bg_vert.hpp NAMESPACE "mmd_shader")
vulkan_compile_shader(INFILE mmd/shader/mmd_bg.frag OUTFILE mmd/shader/mmd_bg_frag.hpp NAMESPACE "mmd_shader")
vulkan_compile_shader(INFILE mmd/shader/mmd_grid.vert OUTFILE mmd/shader/mmd_grid_vert.hpp NAMESPACE "mmd_shader")
vulkan_compile_shader(INFILE mmd/shader/mmd_grid.frag OUTFILE mmd/shader/mmd_grid_frag.hpp NAMESPACE "mmd_shader")

file(GLOB FRAMEWORK_EXT_SRC CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/interaction/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/interaction/platform/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/model/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/texture/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/debug/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/gameplay/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/mmd/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/raytracing/*.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ui/*.cpp")
list(APPEND FRAMEWORK_EXT_SRC
    ${RENDER_DEMO_IMGUI_SOURCES}
    "${CMAKE_CURRENT_SOURCE_DIR}/ui/shader/ui_vert.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/ui/shader/ui_frag.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/mmd/shader/mmd_vert.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/mmd/shader/mmd_frag.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/mmd/shader/mmd_edge_vert.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/mmd/shader/mmd_edge_frag.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/mmd/shader/mmd_shadow_vert.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/mmd/shader/mmd_shadow_geom.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/mmd/shader/mmd_shadow_frag.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/mmd/shader/mmd_ground_shadow_vert.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/mmd/shader/mmd_ground_shadow_frag.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/mmd/shader/mmd_bg_vert.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/mmd/shader/mmd_bg_frag.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/mmd/shader/mmd_grid_vert.hpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/mmd/shader/mmd_grid_frag.hpp")
add_library(frameworkExtensions STATIC ${FRAMEWORK_EXT_SRC})

# Keep the short, unqualified #include "ModelLoader.h" / "GLFWwindow.h" style
# used by all 48 examples: every capability directory is a public include root.
target_include_directories(frameworkExtensions PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/interaction
    ${CMAKE_CURRENT_SOURCE_DIR}/interaction/platform
    ${CMAKE_CURRENT_SOURCE_DIR}/model
    ${CMAKE_CURRENT_SOURCE_DIR}/texture
    ${CMAKE_CURRENT_SOURCE_DIR}/debug
    ${CMAKE_CURRENT_SOURCE_DIR}/gameplay
    ${CMAKE_CURRENT_SOURCE_DIR}/mmd
    ${CMAKE_CURRENT_SOURCE_DIR}/raytracing
    ${CMAKE_CURRENT_SOURCE_DIR}/ui
)
# ImGui is an implementation detail of UIOverlay: not PUBLIC.
target_include_directories(frameworkExtensions PRIVATE ${RENDER_DEMO_IMGUI_DIR})
target_link_libraries(frameworkExtensions PUBLIC myEngine globalConfig)

# ImGui 1.65 predates the warning level this project builds with; silence its
# own sources instead of flooding the build with third-party diagnostics.
if(MSVC)
    set_source_files_properties(${RENDER_DEMO_IMGUI_SOURCES} PROPERTIES COMPILE_OPTIONS "/w")
endif()

# ---- assimp runtime (script-managed headers + run-time DLL binding) --------
# tools/setup_assimp.ps1 always installs the headers and a shared DLL under
# external/assimp.  No assimp symbol is referenced at link time: every entry
# point is fetched with GetProcAddress inside AssimpModelLoader.cpp.  CMake no
# longer probes machine-wide assimp installations; a missing DLL still compiles
# and the loader reports why it is unavailable instead of failing at start.
target_include_directories(frameworkExtensions PUBLIC
    "${CMAKE_SOURCE_DIR}/external/assimp/include")

unset(RENDER_DEMO_ASSIMP_DIR CACHE)  # 旧版本的本机探测变量，已由脚本固定路径取代
unset(RENDER_DEMO_ASSIMP_DLL CACHE)
set(RENDER_DEMO_ASSIMP_DLL "")
file(GLOB _RENDER_DEMO_ASSIMP_DLLS
    "${CMAKE_SOURCE_DIR}/external/assimp/bin/assimp-*.dll")
if(_RENDER_DEMO_ASSIMP_DLLS)
    list(GET _RENDER_DEMO_ASSIMP_DLLS 0 RENDER_DEMO_ASSIMP_DLL)
    # 子目录作用域不会自动向父目录回传：示例在 examples/ 的另一个
    # 子目录里检查这个变量，必须显式提升，否则 POST_BUILD 拷贝不生效。
    set(RENDER_DEMO_ASSIMP_DLL "${RENDER_DEMO_ASSIMP_DLL}" PARENT_SCOPE)
endif()

if(RENDER_DEMO_ASSIMP_DLL)
    target_compile_definitions(frameworkExtensions PRIVATE
        RENDER_DEMO_ASSIMP_DLL_HINT="${RENDER_DEMO_ASSIMP_DLL}")
    message(STATUS "assimp runtime hint: ${RENDER_DEMO_ASSIMP_DLL}")
else()
    message(STATUS "assimp runtime hint: external/assimp/bin/assimp-*.dll not found; "
                   "run tools/setup_external.ps1 -Libraries assimp (assimp formats degrade)")
endif()
