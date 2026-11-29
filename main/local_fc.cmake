set(nes_core "${CMAKE_CURRENT_LIST_DIR}/../.local/nes-core-size/nofrendo")
set(contra_rom "${CMAKE_CURRENT_LIST_DIR}/../.local/contra_mapper4.nes")
set(mario_rom "${CMAKE_CURRENT_LIST_DIR}/../.local/super_mario_bros_zh_tw_mapper3.nes")
if(NOT EXISTS "${nes_core}/mappers/map003.c" OR NOT EXISTS "${nes_core}/mappers/map004.c" OR
        NOT EXISTS "${contra_rom}" OR NOT EXISTS "${mario_rom}")
    message(FATAL_ERROR "Local FC build requires Nofrendo and both local ROMs in .local")
endif()

set(nes_sources
    "${nes_core}/bitmap.c" "${nes_core}/log.c"
    "${nes_core}/cpu/nes6502.c" "${CMAKE_CURRENT_LIST_DIR}/fc_game_core.c"
    "${nes_core}/nes/nes_rom.c" "${nes_core}/nes/nes_ppu.c"
    "${nes_core}/nes/nes_mmc.c" "${nes_core}/nes/nes_pal.c"
    "${nes_core}/nes/nesinput.c" "${nes_core}/sndhrdw/nes_apu.c"
    "${nes_core}/mappers/map003.c" "${nes_core}/mappers/map004.c")
target_sources(${COMPONENT_LIB} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/fc_game.c" ${nes_sources})
target_include_directories(${COMPONENT_LIB} PRIVATE
    "${nes_core}" "${nes_core}/cpu" "${nes_core}/nes"
    "${nes_core}/sndhrdw" "${nes_core}/libsnss")
target_compile_definitions(${COMPONENT_LIB} PRIVATE SZPI_LOCAL_FC=1)
set_source_files_properties(${nes_sources} PROPERTIES COMPILE_OPTIONS "-O3;-Wno-error")
set_source_files_properties("${CMAKE_CURRENT_LIST_DIR}/fc_game.c" PROPERTIES COMPILE_OPTIONS "-O3")
target_add_binary_data(${COMPONENT_LIB} "${contra_rom}" BINARY)
target_add_binary_data(${COMPONENT_LIB} "${mario_rom}" BINARY)
