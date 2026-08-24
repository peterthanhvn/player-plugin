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
        videoitem.h     videoitem.cpp
        planetexture.h  planetexture.cpp
        yuvmaterial.h   yuvmaterial.cpp
        videonode.h     videonode.cpp
        videogeometry.h
        softwarevideonode.h softwarevideonode.cpp
        playerhandle.h  playerhandle.cpp
        audiooutput.h   audiooutput.cpp
        renderclock.h   renderclock.cpp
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

# `player` được link để yuvmaterial.h include được player.h (PlayerPixFmt,
# PlayerFrameInfo). Plugin không hề biết FFmpeg tồn tại.
target_link_libraries(playerqml PRIVATE Qt6::Quick Qt6::Gui Qt6::GuiPrivate Qt6::Multimedia
                                        player ffmpeg)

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
if(WIN32)
    add_custom_command(TARGET playerqml POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_FILE:player> ${FFMPEG_RUNTIME_DLLS} ${PLAYER_SUPPORT_DLLS}
                ${PLAYER_QML_DIR}
        COMMENT "Copying player.dll and the FFmpeg runtime next to the QML plugin")
else()
    # Module QML phải TỰ ĐỦ trên Linux giống Windows: libplayer.so + toàn bộ
    # .so của FFmpeg nằm cạnh plugin, và RPATH của playerqml trỏ $ORIGIN trước
    # tiên (root CMakeLists.txt). Thiếu bước copy này thì bundle chỉ chạy được
    # trên đúng máy đã build nó (RPATH rơi về fallback tuyệt đối
    # ${FFMPEG_ROOT}/lib, vốn không tồn tại trên máy khác) — copy sang máy khác
    # sẽ báo lỗi "cannot open shared object file" cho từng lib FFmpeg.
    add_custom_command(TARGET playerqml POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_FILE:player> ${FFMPEG_RUNTIME_SO}
                ${PLAYER_QML_DIR}
        COMMENT "Copying player.so and the FFmpeg runtime next to the QML plugin")
endif()

set(PLAYER_INSTALL_QML_DIR qml/Player)
install(TARGETS player playerqml
    RUNTIME DESTINATION ${PLAYER_INSTALL_QML_DIR}
    LIBRARY DESTINATION ${PLAYER_INSTALL_QML_DIR})
install(FILES
    ${PLAYER_QML_DIR}/qmldir
    ${PLAYER_QML_DIR}/playerqml.qmltypes
    DESTINATION ${PLAYER_INSTALL_QML_DIR})
if(WIN32)
    install(FILES ${FFMPEG_RUNTIME_DLLS} ${PLAYER_SUPPORT_DLLS}
        DESTINATION ${PLAYER_INSTALL_QML_DIR})
else()
    install(FILES ${FFMPEG_RUNTIME_SO}
        DESTINATION ${PLAYER_INSTALL_QML_DIR})
endif()

file(GENERATE OUTPUT ${CMAKE_BINARY_DIR}/player-plugin.json CONTENT
"{\n  \"packageVersion\": \"${PROJECT_VERSION}\",\n  \"qtVersion\": \"${Qt6_VERSION}\",\n  \"architecture\": \"x64\",\n  \"qmlUri\": \"Player\"\n}\n")
install(FILES ${CMAKE_BINARY_DIR}/player-plugin.json DESTINATION .)
