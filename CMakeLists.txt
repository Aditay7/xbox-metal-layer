cmake_minimum_required(VERSION 3.24)
project(xbox_metal_layer LANGUAGES C CXX OBJCXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_OBJCXX_STANDARD 20)
set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)

add_library(shader_bridge STATIC
    shader-bridge/shader_bridge.cpp
    shader-bridge/rdna2_ir.cpp
)
target_include_directories(shader_bridge PUBLIC include shader-bridge)

add_library(xboxmetal SHARED
    metal-backend/metal_backend.mm
)
target_include_directories(xboxmetal PUBLIC include metal-backend shader-bridge)
target_compile_options(xboxmetal PRIVATE -fobjc-arc)
target_link_libraries(xboxmetal PUBLIC
    shader_bridge
    compression
    "-framework Metal"
    "-framework MetalFX"
    "-framework AudioToolbox"
    "-framework QuartzCore"
    "-framework AppKit"
    "-framework GameController"
    "-framework Foundation"
)

add_executable(xbox-metal-host
    metal-backend/host_daemon.cpp
)
target_link_libraries(xbox-metal-host PRIVATE xboxmetal)

add_executable(XboxMetalLauncher MACOSX_BUNDLE
    ui/XboxMetalLauncher.mm
)
set_target_properties(XboxMetalLauncher PROPERTIES
    MACOSX_BUNDLE_BUNDLE_NAME "XboxMetalLauncher"
    MACOSX_BUNDLE_GUI_IDENTIFIER "com.xmtl.launcher"
    MACOSX_BUNDLE_BUNDLE_VERSION "0.3.0"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "0.3.0"
    BUILD_RPATH "@executable_path/../Frameworks;/Users/aditay/Projects/xbox-metal-layer/build"
)
target_compile_options(XboxMetalLauncher PRIVATE -fobjc-arc)
target_link_libraries(XboxMetalLauncher PRIVATE
    xboxmetal
    "-framework AppKit"
    "-framework Foundation"
)

enable_testing()
add_executable(test_native_metal
    tests/test_native_metal.cpp
)
target_link_libraries(test_native_metal PRIVATE xboxmetal shader_bridge)
add_test(NAME native_metal_and_shader_bridge COMMAND test_native_metal)
