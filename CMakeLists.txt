cmake_minimum_required(VERSION 3.20)
project(glvk_bridge LANGUAGES CXX C)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)   # dlsym hook requires tail-call optimization (-O2)
endif()

option(BUILD_32BIT "Build 32-bit (i386) library" OFF)
option(GLVK_BUILD_TEST "Build the smoke test" OFF)

if(BUILD_32BIT)
  set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -m32")
  set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -m32")
  set(CMAKE_SHARED_LINKER_FLAGS "${CMAKE_SHARED_LINKER_FLAGS} -m32")
  set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -m32")
  set_property(GLOBAL PROPERTY FIND_LIBRARY_USE_LIB64_PATHS OFF)
  set(CMAKE_LIBRARY_ARCHITECTURE "i386-linux-gnu")
  set(CMAKE_SIZEOF_VOID_P 4)
  list(PREPEND CMAKE_LIBRARY_PATH /usr/lib32 /usr/lib/i386-linux-gnu)
  if(DEFINED ENV{PKG_CONFIG_PATH} AND NOT "$ENV{PKG_CONFIG_PATH}" STREQUAL "")
    set(ENV{PKG_CONFIG_PATH} "/usr/lib32/pkgconfig:/usr/lib/i386-linux-gnu/pkgconfig:$ENV{PKG_CONFIG_PATH}")
  else()
    set(ENV{PKG_CONFIG_PATH} "/usr/lib32/pkgconfig:/usr/lib/i386-linux-gnu/pkgconfig")
  endif()
  set(GLVK_INSTALL_LIBDIR "lib32")
else()
  set(GLVK_INSTALL_LIBDIR "lib64")
endif()

find_package(Vulkan REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(DEPS REQUIRED IMPORTED_TARGET wayland-client wayland-egl egl x11 gl)

add_library(glvk SHARED src/hooks.cpp src/bridge.cpp src/vk_bridge.cpp)
target_link_libraries(glvk PRIVATE Vulkan::Vulkan PkgConfig::DEPS ${CMAKE_DL_LIBS})
set_target_properties(glvk PROPERTIES CXX_VISIBILITY_PRESET hidden)
target_compile_options(glvk PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
target_compile_definitions(glvk PRIVATE
  WL_EGL_PLATFORM
  EGL_NO_X11
  VK_USE_PLATFORM_WAYLAND_KHR
  VK_USE_PLATFORM_XLIB_KHR
)
target_link_options(glvk PRIVATE
  -static-libstdc++
  -static-libgcc
  -Wl,--no-undefined
  -Wl,--exclude-libs,ALL
)

install(TARGETS glvk LIBRARY DESTINATION "${GLVK_INSTALL_LIBDIR}")
install(PROGRAMS "${CMAKE_CURRENT_SOURCE_DIR}/makobridge" DESTINATION bin)

if(GLVK_BUILD_TEST)
  pkg_check_modules(GLES REQUIRED IMPORTED_TARGET glesv2)
  add_executable(glvk_smoke test/smoke.cpp)
  target_link_libraries(glvk_smoke PRIVATE PkgConfig::DEPS PkgConfig::GLES)
endif()