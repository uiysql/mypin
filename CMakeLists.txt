cmake_minimum_required(VERSION 3.16)

project(mypin VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_INCLUDE_CURRENT_DIR ON)

find_package(Qt5 5.12 REQUIRED COMPONENTS Core Gui Widgets Svg Network)

set(MYPIN_SOURCES
    src/main.cpp

    src/infra/paths.h
    src/infra/paths.cpp
    src/infra/logger.h
    src/infra/logger.cpp
    src/infra/config.h
    src/infra/config.cpp
    src/infra/task_scheduler.h
    src/infra/task_scheduler.cpp

    src/domain/annotation.h
    src/domain/capture_document.h
    src/domain/capture_document.cpp

    src/services/render_service.h
    src/services/render_service.cpp
    src/services/screen_capture_service.h
    src/services/screen_capture_service.cpp
    src/services/image_io_service.h
    src/services/image_io_service.cpp
    src/services/ocr_service.h
    src/services/ocr_service.cpp
    src/services/ocr_windows_provider.h
    src/services/ocr_windows_provider.cpp
    src/services/ocr_rapid_provider.h
    src/services/ocr_rapid_provider.cpp

    src/platform/screen_mapper.h
    src/platform/screen_mapper.cpp
    src/platform/win_window_query.h
    src/platform/win_window_query.cpp
    src/platform/hotkey_manager.h
    src/platform/hotkey_manager.cpp

    src/app/action_registry.h
    src/app/action_registry.cpp
    src/app/pin_manager.h
    src/app/pin_manager.cpp
    src/app/long_capture_controller.h
    src/app/long_capture_controller.cpp
    src/app/application.h
    src/app/application.cpp

    src/ui/theme.h
    src/ui/theme.cpp
    src/ui/overlay_window.h
    src/ui/overlay_window.cpp
    src/ui/pin_window.h
    src/ui/pin_window.cpp
    src/ui/settings_dialog.h
    src/ui/settings_dialog.cpp
    src/ui/preview_dialogs.h
    src/ui/preview_dialogs.cpp

    resources/resources.qrc
    resources/app.rc
)

add_executable(mypin WIN32 ${MYPIN_SOURCES})

target_include_directories(mypin PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/3rdparty/uia
    ${CMAKE_CURRENT_SOURCE_DIR}/ocr/onnxruntime/include
)

target_link_libraries(mypin PRIVATE
    Qt5::Core
    Qt5::Gui
    Qt5::Widgets
    Qt5::Svg
    Qt5::Network
    user32
    dwmapi
    ole32
    oleaut32
    oleacc
    shell32
)

target_compile_definitions(mypin PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    QT_NO_DEBUG_OUTPUT
)

if (MSVC)
    target_compile_options(mypin PRIVATE /utf-8)
endif()
