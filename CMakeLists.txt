cmake_minimum_required(VERSION 3.22)
project(render_demo LANGUAGES CXX)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# All sources in this repository are UTF-8; make MSVC read them as such
# regardless of the system code page (otherwise help strings containing CJK
# characters can be misparsed as DBCS and break string literals).
if(MSVC)
    add_compile_options(/utf-8)
endif()

find_package(Vulkan REQUIRED)
if(Vulkan_FOUND AND NOT TARGET Vulkan::Headers)
    add_library(Vulkan::Headers INTERFACE IMPORTED)
    set_target_properties(Vulkan::Headers PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${Vulkan_INCLUDE_DIRS}")
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_LIST_DIR}/cmake")
include(CTest)
include(render_test)
include(vulkan_shader_compiler)

# Generated configuration: absolute path to the repository root.
set(PROJECT_ROOT_PATH "${CMAKE_CURRENT_SOURCE_DIR}")
configure_file(configuration/root_directory.h.in ${CMAKE_CURRENT_BINARY_DIR}/generated/root_directory.h @ONLY)

# ---------------------------------------------------------------------------
# 三方依赖（external/）由 tools/setup_external.ps1 下载并按需编译，整个目录
# 不入 Git。构建前先做存在性检查，缺失时给出可直接执行的修复命令。
# ---------------------------------------------------------------------------
set(RENDER_DEMO_EXTERNAL_DIR "${CMAKE_CURRENT_SOURCE_DIR}/external")
function(render_demo_require_external relative_path)
    if(NOT EXISTS "${RENDER_DEMO_EXTERNAL_DIR}/${relative_path}")
        message(FATAL_ERROR
            "缺少三方依赖文件: external/${relative_path}\n"
            "请先运行: powershell -ExecutionPolicy Bypass -File tools/setup_external.ps1")
    endif()
endfunction()

render_demo_require_external("glm/include/glm/glm.hpp")
render_demo_require_external("glfw/include/GLFW/glfw3.h")
render_demo_require_external("glfw/lib/glfw3.lib")
render_demo_require_external("stb_image.h")
render_demo_require_external("tiny_obj_loader.h")
render_demo_require_external("tinygltf/tiny_gltf.h")
render_demo_require_external("tinygltf/json.hpp")
render_demo_require_external("assimp/include/assimp/scene.h")

# ---------------------------------------------------------------------------
# Layering (see DESIGN.md 30).  Each layer only depends on the ones above it:
#   globalConfig         include dirs / link libs shared by everything
#   myEngine (src/)      core renderer, no dependency on anything below
#   frameworkExtensions  interaction / model / texture / debug-dump / UI capabilities
#   example_common       example-side glue (configs / font atlas)
#   examples/*           48 demo executables
# The only link-time third-party SDK dependency is FreeType, kept in
# example_common behind RENDER_DEMO_HAS_FREETYPE; all dependencies under
# external/ are produced by tools/setup_external.ps1 and are not tracked.
# ---------------------------------------------------------------------------

# globalConfig: the single interface target providing include dirs and link libs.
add_library(globalConfig INTERFACE)
target_include_directories(globalConfig INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/examples/common>
    $<BUILD_INTERFACE:${RENDER_DEMO_EXTERNAL_DIR}>
    $<BUILD_INTERFACE:${RENDER_DEMO_EXTERNAL_DIR}/glm/include>
    $<BUILD_INTERFACE:${RENDER_DEMO_EXTERNAL_DIR}/glfw/include>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_BINARY_DIR}/generated>
)
target_link_directories(globalConfig INTERFACE ${RENDER_DEMO_EXTERNAL_DIR}/glfw/lib)
if(EXISTS "${RENDER_DEMO_EXTERNAL_DIR}/glfw/lib/glfw3d.lib")
    # 脚本同时产出 Debug / Release 静态库，按配置选择，避免 Debug 链接
    # Release 版 GLFW 时触发 LNK4098。
    target_link_libraries(globalConfig INTERFACE
        debug glfw3d
        optimized glfw3
        Vulkan::Vulkan)
else()
    target_link_libraries(globalConfig INTERFACE glfw3 Vulkan::Vulkan)
endif()

# myEngine: the core static library.
file(GLOB ENGINE_SRC CONFIGURE_DEPENDS "src/*.cpp")
add_library(myEngine STATIC ${ENGINE_SRC})
target_link_libraries(myEngine PUBLIC globalConfig)

# frameworkExtensions (extensions/): interaction, UI, model loaders, texture
# loaders, PPM dump.  Defined after myEngine because it uses the core's
# ImageReadback / typedefs.
add_subdirectory(extensions)

# example_common: example-side shared host/CLI/verification layer plus headers.
# The host sources now live here and link frameworkExtensions (GLFWwindow,
# Camera, FontAtlas, ImageDump, ...), same public include dirs as before.
add_library(example_common STATIC
    examples/common/CommandLine.cpp
    examples/common/ExampleHarness.cpp
    examples/common/VerifyContext.cpp
    examples/common/CapabilityGate.cpp
    examples/common/GoldenCheck.cpp
    examples/common/harness/AppHost.cpp
    examples/common/harness/DumpService.cpp
    examples/common/harness/Example.cpp
    examples/common/harness/FrameRunner.cpp)
target_link_libraries(example_common PUBLIC globalConfig frameworkExtensions)

# ---- FreeType for extensions/ui/FontAtlas.cpp -----------------------------
# Unlike assimp this is a *link-time* dependency: the glyph rasteriser is called
# on the CPU once at load time, so there is nothing to defer.
# tools/setup_freetype.ps1 always installs headers and static libraries into
# external/freetype; CMake no longer probes machine-wide FreeType or LearnOpenGL
# paths.  A missing library skips text_rendering and breakout (the only two
# examples that include FontAtlas.h).
#
# The dedicated include root is deliberate: pointing at LearnOpenGL's own
# includes/ directory also brings its GLFW/glm/stb_image copies into scope,
# and since a target's own include dirs are searched *before* the ones it
# inherits, that silently shadowed the headers this project builds with
# (GLFW_TRUE undeclared, stbi_load_16_from_memory missing).
unset(RENDER_DEMO_FREETYPE_DIR CACHE) # 旧版本的本机探测变量，已由脚本固定路径取代
set(RENDER_DEMO_FREETYPE_DIR "${RENDER_DEMO_EXTERNAL_DIR}/freetype")
if(EXISTS "${RENDER_DEMO_FREETYPE_DIR}/include")
    target_include_directories(frameworkExtensions PRIVATE "${RENDER_DEMO_FREETYPE_DIR}/include")
endif()

set(RENDER_DEMO_HAS_FREETYPE OFF)
if(EXISTS "${RENDER_DEMO_FREETYPE_DIR}/lib/freetype.lib")
    set(RENDER_DEMO_HAS_FREETYPE ON)
    if(EXISTS "${RENDER_DEMO_FREETYPE_DIR}/lib/freetyped.lib")
        # 脚本同时产出 Debug / Release 静态库；混用会在 Debug 链接时触发
        # LNK4098（MSVCRT 与 MSVCRTD 冲突），所以按配置选择。
        target_link_libraries(frameworkExtensions PUBLIC
            debug "${RENDER_DEMO_FREETYPE_DIR}/lib/freetyped.lib"
            optimized "${RENDER_DEMO_FREETYPE_DIR}/lib/freetype.lib")
        message(STATUS "FreeType: external/freetype/lib/{freetype,freetyped}.lib")
    else()
        target_link_libraries(frameworkExtensions PUBLIC "${RENDER_DEMO_FREETYPE_DIR}/lib/freetype.lib")
        message(STATUS "FreeType: external/freetype/lib/freetype.lib")
    endif()
    target_compile_definitions(frameworkExtensions PRIVATE RENDER_DEMO_HAS_FREETYPE=1)
else()
    message(STATUS "FreeType: external/freetype/lib/freetype.lib not found; "
                   "run tools/setup_external.ps1 -Libraries freetype (text_rendering/breakout skipped)")
endif()

add_subdirectory(examples)

# Manifest check (test framework design doc 4.8): validates tests/manifest.json
# against the example directories, declared assets and golden baselines.
if(BUILD_TESTING)
    add_test(NAME manifest_check
             COMMAND ${CMAKE_COMMAND} -DPROJECT_SOURCE_DIR=${PROJECT_SOURCE_DIR}
                     -P ${PROJECT_SOURCE_DIR}/tests/check_manifest.cmake)
    set_tests_properties(manifest_check PROPERTIES LABELS "cpu" TIMEOUT 60)
endif()
