# 连接层：把 scrcpy-server 推上设备、拉起来、把视频和控制两条 socket 建好。
# 内部全是阻塞的 waitFor*，必须在工作线程里调用。
add_library(qsc_session STATIC
    direct_video.cpp
    direct_video.h
    server_args.cpp
    server_session.cpp
    server_args.h
    server_session.h
)

# 桥接程序是预编译的 DEX，桌面端构建无需 Android SDK。更新源文件后运行 android/direct/build.ps1。
function(qs_deploy_direct target)
    set(jar "${PROJECT_SOURCE_DIR}/android/direct/qsc-direct.jar")
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${jar}")
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${jar}" "$<TARGET_FILE_DIR:${target}>/qsc-direct.jar"
        VERBATIM)
endfunction()

target_include_directories(qsc_session PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)

target_link_libraries(qsc_session PUBLIC qsc_base qsc_adb qsc_protocol Qt6::Network)
