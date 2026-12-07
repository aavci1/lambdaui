add_executable(paragraph_cache_bench paragraph_cache/bench.cpp)
target_include_directories(paragraph_cache_bench PRIVATE
  ${LAMBDAUI_FRAMEWORK_INCLUDE_DIR}
  ${LAMBDAUI_FRAMEWORK_SOURCE_DIR})
target_link_libraries(paragraph_cache_bench PRIVATE lambdaui)
set_target_properties(paragraph_cache_bench PROPERTIES CXX_STANDARD 23)

if(LAMBDAUI_PLATFORM_MACOS)
  add_executable(scene_render_bench scene_render/bench.mm)
  target_include_directories(scene_render_bench PRIVATE
    ${LAMBDAUI_FRAMEWORK_INCLUDE_DIR}
    ${LAMBDAUI_FRAMEWORK_SOURCE_DIR})
  target_link_libraries(scene_render_bench PRIVATE lambdaui "-framework Metal" "-framework Foundation")
  target_compile_options(scene_render_bench PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
  set_target_properties(scene_render_bench PROPERTIES CXX_STANDARD 23)

  add_executable(mount_resize_bench mount_resize/bench.cpp)
  target_include_directories(mount_resize_bench PRIVATE
    ${LAMBDAUI_FRAMEWORK_INCLUDE_DIR}
    ${LAMBDAUI_FRAMEWORK_SOURCE_DIR})
  target_link_libraries(mount_resize_bench PRIVATE lambdaui)
  set_target_properties(mount_resize_bench PROPERTIES CXX_STANDARD 23)
endif()
