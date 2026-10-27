# KHÔNG ghim version: plugin phải build được với đúng bản Qt mà PySide6 mang theo,
# và bản đó thay đổi theo requirements.txt. build.ps1 mới là chỗ kiểm tra khớp —
# nó so Qt SDK với qVersion() của PySide6 rồi mới cấu hình.
find_package(Qt6 6.7 REQUIRED COMPONENTS Quick Gui Multimedia ShaderTools)

# Ở 6.7.3, GuiPrivate KHÔNG phải component tìm được riêng — không có
# Qt6GuiPrivateConfig.cmake; target Qt6::GuiPrivate được định nghĩa sẵn bên
# trong Qt6GuiConfig.cmake ngay khi find_package ở trên chạy xong.
# Từ khoảng 6.8+ (xác nhận trên 6.11.1), Qt tách GuiPrivate ra thành package
# CMake riêng (Qt6GuiPrivateConfig.cmake) — target không còn tự nhiên xuất
# hiện nữa, phải find_package thêm một lần. Kiểm tra TARGET trước khi gọi để
# một dòng CMakeLists.txt này chạy được trên cả hai: nếu Gui đã tạo sẵn target
# thì bỏ qua, chưa có thì tìm gói riêng.
if(NOT TARGET Qt6::GuiPrivate)
  find_package(Qt6 REQUIRED COMPONENTS GuiPrivate)
endif()

qt_standard_project_setup(REQUIRES 6.5)

# PLUGIN_TARGET trỏ về chính backing target: module chỉ còn MỘT DLL.
# Mặc định Qt sinh hai DLL (playerqml.dll + playerqmlplugin.dll) và cái sau phụ
# thuộc cái trước; khi QML engine nạp plugin, phụ thuộc chéo đó không phải lúc
# nào cũng giải quyết được, và lỗi hiện ra chỉ là "The specified module could
# not be found" — không nói DLL nào thiếu. Một DLL thì không có vấn đề đó.
qt_add_qml_module(playerqml
    URI Player
    VERSION 1.0
    PLUGIN_TARGET playerqml
    OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/qml/Player
    SOURCES
        qml/videoitem.h     qml/videoitem.cpp
        render/planetexture.h  render/planetexture.cpp
        render/yuvmaterial.h   render/yuvmaterial.cpp
        render/videonode.h     render/videonode.cpp
        render/videogeometry.h
        render/softwarevideonode.h render/softwarevideonode.cpp
        playback/playerhandle.h  playback/playerhandle.cpp
        runtime/playermanager.h runtime/playermanager.cpp
        runtime/applicationshutdown.h runtime/applicationshutdown.cpp
        runtime/processstartup.h runtime/processstartup.cpp
        api/plugin_api.h api/plugin_api.cpp
        audio/audiooutput.h   audio/audiooutput.cpp
        render/renderclock.h   render/renderclock.cpp
        render/nv12shader.h    render/nv12shader.cpp
        render/colormatrix.h
)

# PREFIX là "/" chứ không phải "/shaders": qt_add_shaders lấy đường dẫn tương
# đối của file (`shaders/yuv.vert`) làm alias rồi mới ghép PREFIX vào trước.
# Đặt PREFIX "/shaders" sẽ cho ra ":/shaders/shaders/yuv.vert.qsb" — lặp thư mục.
# Sai đường dẫn này không hề lộ ra lúc build; nó khiến shader không nạp được và
# tiến trình segfault ngay lần render đầu.
qt_add_shaders(playerqml "playerqml_shaders"
    BATCHABLE
    PREFIX "/"
    FILES
        shaders/yuv.vert
        shaders/yuv_i420.frag
        shaders/yuv_nv12.frag
        shaders/bgra.frag
)

# `player` được link để render/yuvmaterial.h include được player.h (PlayerPixFmt,
# PlayerFrameInfo). Plugin không hề biết FFmpeg tồn tại.
# qmltyperegistrar generates an unqualified include for QML_ELEMENT headers.
target_include_directories(playerqml PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/qml)

target_link_libraries(playerqml PRIVATE Qt6::Quick Qt6::Gui Qt6::GuiPrivate Qt6::Multimedia
                                        player ffmpeg)

# NV12 present shader (Nv12Shader): HLSL compiled at build time by fxc
# (player_nv12_shader_headers, root CMakeLists.txt). The plugin cannot work
# without it, so a missing fxc is fatal here (the optional tools just skip).
if(WIN32)
    if(NOT PLAYER_FXC)
        message(FATAL_ERROR "fxc.exe (Windows SDK) not found: the QML plugin needs it "
                            "to compile plugin/shaders/nv12_present.hlsl. Set PLAYER_FXC.")
    endif()
    player_nv12_shader_headers(playerqml)
endif()

# OUTPUT_DIRECTORY chỉ quyết định chỗ đặt qmldir/qmltypes; DLL vẫn rơi vào thư
# mục build mặc định. QML engine lại tìm plugin NGAY CẠNH qmldir, nên phải kéo
# cả hai target về đó. Generator của Visual Studio còn tự chèn thêm thư mục con
# theo cấu hình (Release/Debug), nên phải đặt cả biến thể _<CONFIG> để triệt.
set(PLAYER_QML_DIR ${CMAKE_BINARY_DIR}/qml/Player)

foreach(_target playerqml playerqmlplugin)
    if(TARGET ${_target})
        set_target_properties(${_target} PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY         ${PLAYER_QML_DIR}
            RUNTIME_OUTPUT_DIRECTORY_DEBUG   ${PLAYER_QML_DIR}
            RUNTIME_OUTPUT_DIRECTORY_RELEASE ${PLAYER_QML_DIR}
            LIBRARY_OUTPUT_DIRECTORY         ${PLAYER_QML_DIR}
            LIBRARY_OUTPUT_DIRECTORY_DEBUG   ${PLAYER_QML_DIR}
            LIBRARY_OUTPUT_DIRECTORY_RELEASE ${PLAYER_QML_DIR})
    endif()
endforeach()

# Module QML phải TỰ ĐỦ: player.dll và toàn bộ DLL của FFmpeg đều nằm cạnh
# plugin.
#
# Lý do không thể trông vào PATH hay os.add_dll_directory, cả hai đều vô dụng ở
# đây khi chạy dưới Python:
#   - Từ Python 3.8, trình thông dịch gọi SetDefaultDllDirectories, loại PATH
#     khỏi thứ tự tìm DLL của TOÀN TIẾN TRÌNH — kể cả các lời gọi LoadLibrary
#     của Qt.
#   - Qt nạp plugin bằng LOAD_WITH_ALTERED_SEARCH_PATH, cơ chế không dùng danh
#     sách thư mục mà os.add_dll_directory đăng ký.
# Kết quả: chỉ còn thư mục của chính plugin là chắc chắn được tra. Thiếu một DLL
# nào đó thì Qt chỉ nói "The specified module could not be found", không cho biết
# thiếu cái gì.
#
# Linux cũng vậy: libplayer.so + toàn bộ .so của FFmpeg nằm cạnh plugin, và
# RPATH của playerqml trỏ $ORIGIN trước tiên (root CMakeLists.txt). Thiếu bước
# copy này thì bundle chỉ chạy được trên đúng máy đã build nó.
add_custom_command(TARGET playerqml POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:player> ${PLAYER_RUNTIME_FILES}
            ${PLAYER_QML_DIR}
    COMMENT "Copying the player library and the FFmpeg runtime next to the QML plugin")

set(PLAYER_INSTALL_QML_DIR qml/Player)
install(TARGETS player playerqml
    RUNTIME DESTINATION ${PLAYER_INSTALL_QML_DIR}
    LIBRARY DESTINATION ${PLAYER_INSTALL_QML_DIR})
install(FILES
    ${PLAYER_QML_DIR}/qmldir
    ${PLAYER_QML_DIR}/playerqml.qmltypes
    DESTINATION ${PLAYER_INSTALL_QML_DIR})
install(FILES ${PLAYER_RUNTIME_FILES}
    DESTINATION ${PLAYER_INSTALL_QML_DIR})

file(GENERATE OUTPUT ${CMAKE_BINARY_DIR}/player-plugin.json CONTENT
"{\n  \"packageVersion\": \"${PROJECT_VERSION}\",\n  \"qtVersion\": \"${Qt6_VERSION}\",\n  \"architecture\": \"x64\",\n  \"qmlUri\": \"Player\"\n}\n")
install(FILES ${CMAKE_BINARY_DIR}/player-plugin.json DESTINATION .)

add_executable(test_player_manager
    ../tests/test_player_manager.cpp
    runtime/playermanager.cpp runtime/playermanager.h
    runtime/applicationshutdown.cpp runtime/applicationshutdown.h
    playback/playerhandle.cpp playback/playerhandle.h audio/audiooutput.cpp audio/audiooutput.h)
target_include_directories(test_player_manager PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(test_player_manager PRIVATE Qt6::Gui Qt6::Multimedia player ffmpeg)
player_copy_runtime(test_player_manager)

foreach(scenario queued inflight held handles quit window autoquit autowindow tray)
    add_test(NAME test_player_manager_${scenario}
        COMMAND test_player_manager ${scenario})
    set_tests_properties(test_player_manager_${scenario} PROPERTIES
        TIMEOUT 15
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    # Windows resolves Qt6*.dll through PATH; Linux uses the build RPATH.
    if(WIN32)
        set_tests_properties(test_player_manager_${scenario} PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
    endif()
endforeach()

# Luật nhịp của RenderClock là hàm thuần (render/renderpacing.h) — test chỉ cần
# Qt6::Core, không cần event loop hay GPU.
add_executable(test_render_pacing ../tests/test_render_pacing.cpp)
target_include_directories(test_render_pacing PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(test_render_pacing PRIVATE Qt6::Core)
add_test(NAME test_render_pacing COMMAND test_render_pacing)
if(WIN32)
    set_tests_properties(test_render_pacing PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
endif()

# Nv12Shader: pure helpers + real draws on every D3D11 adapter (WARP when
# none), compared with a CPU reference and the video processor. No Qt. Exit 77
# when no device can sample NV12 (CI VM): reported as skipped.
if(WIN32)
    add_executable(test_nv12_shader ../tests/test_nv12_shader.cpp
        render/nv12shader.cpp)
    player_nv12_shader_headers(test_nv12_shader)
    target_include_directories(test_nv12_shader PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/core/player/include)
    # No player library: diagnostics compile out; failures surface as return values.
    target_compile_definitions(test_nv12_shader PRIVATE PLAYER_STATIC PLAYER_ENABLE_DIAGNOSTIC_LOG=0)
    target_link_libraries(test_nv12_shader PRIVATE d3d11 dxgi)
    add_test(NAME test_nv12_shader COMMAND test_nv12_shader)
    set_tests_properties(test_nv12_shader PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
endif()
