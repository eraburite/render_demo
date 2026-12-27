add_render_example(mmd2obj mmd2obj.cpp)

# 纯 CPU 示例（不创建窗口 / Vulkan）：测试输出写到构建目录，避免污染源码根。
add_render_test(mmd2obj LABELS "cpu"
    ARGS --model assets/models/formats/sample.pmx
         --vmd assets/models/formats/sample.vmd
         --time 1
         --output ${CMAKE_CURRENT_BINARY_DIR}/mmd2obj_smoke.obj)
