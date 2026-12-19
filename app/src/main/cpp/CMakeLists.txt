cmake_minimum_required(VERSION 3.22.1)
project(liquidglass C CXX)
set(CMAKE_CXX_STANDARD 17)
set(GLUE ${ANDROID_NDK}/sources/android/native_app_glue)
add_library(native_app_glue STATIC ${GLUE}/android_native_app_glue.c)
target_include_directories(native_app_glue PUBLIC ${GLUE})
add_library(liquidglass SHARED main.cpp)
target_compile_options(liquidglass PRIVATE -O3 -ffast-math -flto -fno-exceptions -fno-rtti
                       -fvisibility=hidden -ffunction-sections -fdata-sections)
set_target_properties(liquidglass PROPERTIES
    LINK_FLAGS "-u ANativeActivity_onCreate -flto -Wl,--gc-sections -Wl,--icf=all")
target_link_libraries(liquidglass native_app_glue EGL GLESv3 android log)
