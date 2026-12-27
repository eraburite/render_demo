add_render_example(model_viewer model_viewer.cpp)

# AssimpModelLoader resolves the importer by bare file name first, so put a copy
# next to the executable when CMake found an SDK.  Nothing is linked against it:
# a missing DLL only makes the assimp formats unavailable at run time.
if(RENDER_DEMO_ASSIMP_DLL)
    add_custom_command(TARGET model_viewer POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${RENDER_DEMO_ASSIMP_DLL}" "$<TARGET_FILE_DIR:model_viewer>/assimp-vc140-mt.dll"
        COMMENT "Copying the assimp runtime next to model_viewer")
endif()
add_render_test(model_viewer LABELS "smoke;gpu")
# 蒙皮动画冒烟：独立加载 VMD（与模型解耦）并走 GPU 蒙皮路径。
add_render_test(model_viewer TEST_NAME model_viewer_skinned_smoke LABELS "smoke;gpu"
    ARGS --model assets/models/formats/sample.pmx
         --anim assets/models/formats/sample.vmd
         --time 1)
# 内嵌剪辑冒烟（原 skeletal_animation 场景并入）：assimp .dae + Model::clips。
add_render_test(model_viewer TEST_NAME model_viewer_clip_smoke LABELS "smoke;gpu"
    ARGS --model assets/models/vampire/dancing_vampire.dae
         --clip 0
         --time 0.57)
