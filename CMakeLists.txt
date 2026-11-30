cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(szpi_pocket_tools VERSION 0.4.0)

# Keep software rasterization fast even when the rest of the firmware uses debug optimization.
idf_component_get_property(lvgl_library lvgl__lvgl COMPONENT_LIB)
target_compile_options(${lvgl_library} PRIVATE -O2)

