# GuiPrivate KHÔNG phải component tìm được — không có Qt6GuiPrivateConfig.cmake.
# Target Qt6::GuiPrivate được định nghĩa sẵn bên trong Qt6GuiConfig.cmake, nên
# chỉ cần tìm Gui rồi link thẳng vào target đó.
find_package(Qt6 6.7.3 EXACT REQUIRED COMPONENTS Quick Gui ShaderTools)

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
)

# `player` được link để yuvmaterial.h include được player.h (PlayerPixFmt,
# PlayerFrameInfo). Plugin không hề biết FFmpeg tồn tại.
target_link_libraries(playerqml PRIVATE Qt6::Quick Qt6::Gui Qt6::GuiPrivate player)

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
