cmake_minimum_required(VERSION 3.16)
project(G1000Streamer LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Path to the extracted X-Plane 12 SDK (XPSDK400 or newer)
set(XPLANE_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/SDK" CACHE PATH "Path to X-Plane SDK folder containing CHeaders and Libraries")

if(NOT EXISTS "${XPLANE_SDK_DIR}/CHeaders/XPLM/XPLMDisplay.h")
    message(FATAL_ERROR "X-Plane 12 SDK not found at ${XPLANE_SDK_DIR}. Download XPSDK411 from https://developer.x-plane.com/sdk/plugin-sdk-downloads/ and extract the SDK folder into plugin/SDK/")
endif()

option(USE_STB_JPEG "Use public-domain stb_image_write.h for JPEG encoding instead of Windows GDI+" OFF)

add_library(G1000Streamer SHARED src/G1000Streamer.cpp)

target_include_directories(G1000Streamer PRIVATE
    "${XPLANE_SDK_DIR}/CHeaders/XPLM"
    "${XPLANE_SDK_DIR}/CHeaders/Widgets"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party"
)

target_compile_definitions(G1000Streamer PRIVATE
    XPLM200=1
    XPLM210=1
    XPLM300=1
    XPLM301=1
    XPLM303=1
    XPLM400=1
    XPLM410=1
)

if(WIN32)
    target_compile_definitions(G1000Streamer PRIVATE
        IBM=1
        APL=0
        LIN=0
        NOMINMAX
    )
    if(USE_STB_JPEG)
        target_compile_definitions(G1000Streamer PRIVATE G1000_USE_STB=1)
    endif()

    target_link_libraries(G1000Streamer PRIVATE
        "${XPLANE_SDK_DIR}/Libraries/Win/XPLM_64.lib"
        opengl32
        ws2_32
    )
    if(NOT USE_STB_JPEG)
        target_link_libraries(G1000Streamer PRIVATE gdiplus ole32)
    endif()

    if(MSVC)
        target_compile_options(G1000Streamer PRIVATE /W4 /EHsc)
    endif()

    set_target_properties(G1000Streamer PROPERTIES
        PREFIX ""
        OUTPUT_NAME "win"
        SUFFIX ".xpl"
    )
elseif(UNIX AND NOT APPLE)
    find_package(Threads REQUIRED)
    find_package(OpenGL REQUIRED)

    target_compile_definitions(G1000Streamer PRIVATE
        IBM=0
        APL=0
        LIN=1
        G1000_USE_STB=1
    )

    target_compile_options(G1000Streamer PRIVATE
        -Wall
        -Wextra
        -Wpedantic
        -fPIC
        -fvisibility=hidden
    )

    # X-Plane resolves XPLM_* symbols dynamically from the host process on Linux
    target_link_libraries(G1000Streamer PRIVATE
        OpenGL::GL
        Threads::Threads
        ${CMAKE_DL_LIBS}
    )

    set_target_properties(G1000Streamer PROPERTIES
        PREFIX ""
        OUTPUT_NAME "lin"
        SUFFIX ".xpl"
    )
else()
    message(FATAL_ERROR "Unsupported platform for G1000Streamer (supports Windows and Linux).")
endif()
