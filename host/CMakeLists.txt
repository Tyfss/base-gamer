cmake_minimum_required(VERSION 3.20)
project(BaseGamerHost LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

add_executable(BaseGamerHost WIN32
    src/main.cpp
    src/engine.cpp
    src/config.cpp
    src/log.cpp
    src/crypto.cpp
    src/remote.cpp
    src/library.cpp
    src/audio_route.cpp
    src/libserver.cpp
    src/cursor.cpp
    src/theme.cpp
    res/basegamer.rc
    src/capture.cpp
    src/amf_encoder.cpp
    src/mf_encoder.cpp
    src/net.cpp
    src/input.cpp
    src/audio.cpp
    third_party/vigemclient/src/ViGEmClient.cpp
    third_party/qrcodegen/qrcodegen.cpp
)

target_include_directories(BaseGamerHost PRIVATE src third_party/amf/include third_party/vigemclient/include third_party/qrcodegen)
target_compile_definitions(BaseGamerHost PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE _WIN32_WINNT=0x0A00)

if(MSVC)
    target_compile_options(BaseGamerHost PRIVATE /W3 /utf-8)
endif()

target_link_libraries(BaseGamerHost PRIVATE d3d11 dxgi ws2_32 iphlpapi winmm ole32 setupapi shell32 user32 gdi32 advapi32 bcrypt winhttp comdlg32 version windowscodecs uuid mfplat mfuuid oleaut32 crypt32 dwmapi uxtheme)
