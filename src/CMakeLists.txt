# Shared, header-only helpers and the portable driver sources live here.
# Per-port translation units live in src/linux and src/windows.

add_library(wb_headers INTERFACE)
target_include_directories(wb_headers INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${PROJECT_SOURCE_DIR}/build")

add_subdirectory(drivers)

# HeadsetControl (third_party/HeadsetControl, GPL-3.0) is built as a static library and linked into
# wb_drivers: src/drivers/headsetcontrol.cpp drives it through the C API in lib/headsetcontrol_c.h.
set(HSC_DIR "${PROJECT_SOURCE_DIR}/third_party/HeadsetControl")
if(NOT EXISTS "${HSC_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "HeadsetControl submodule missing - run: git submodule update --init")
endif()
set(HEADSETCONTROL_VERSION "4.3.0" CACHE STRING "" FORCE)
set(BUILD_SHARED_LIBRARY OFF CACHE BOOL "" FORCE)
set(BUILD_UNIT_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory("${HSC_DIR}" "${CMAKE_BINARY_DIR}/headsetcontrol")
target_link_libraries(wb_drivers PUBLIC headsetcontrol_lib)
