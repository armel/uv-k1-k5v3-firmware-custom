cmake_minimum_required(VERSION 3.22)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)


if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "Debug")
endif()

set(CMAKE_PROJECT_NAME f4hwn)

# Enable compile command to ease indexing with e.g. clangd
set(CMAKE_EXPORT_COMPILE_COMMANDS TRUE)

project(${CMAKE_PROJECT_NAME})
message("Build type: " ${CMAKE_BUILD_TYPE})

enable_language(C ASM)

option(DEV "Prepare the rolling Fusion development firmware" OFF)

find_package(Git QUIET)
set(BUILD_COMMIT "unknown")
if(GIT_FOUND AND EXISTS "${CMAKE_SOURCE_DIR}/.git")
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" rev-parse --short HEAD
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        OUTPUT_VARIABLE BUILD_COMMIT
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )
    if(NOT BUILD_COMMIT)
        set(BUILD_COMMIT "unknown")
    endif()
endif()

if(ENABLE_FEAT_F4HWN)
    if(NOT AUTHOR_STRING_1)
        set(AUTHOR_STRING_1 "EGZUMER-F4HWN")
    endif()
    if(NOT AUTHOR_STRING_2)
        set(AUTHOR_STRING_2 "Brass")
    endif()
    if(NOT VERSION_STRING_1)
        set(VERSION_STRING_1 "v0.22")
    endif()
    # Two versions, kept apart on purpose:
    #
    # VERSION_STRING_2 = the F4HWN Fusion release this tree is merged up to
    #   (set in the "default" preset, bumped on each upstream merge). It is
    #   what host tools see in the UART hello: UV Studio picks the calibration
    #   address, app slot count and UI from its vX.Y.Z.
    # BRASS_VERSION = our own release (the git tag in the release workflow,
    #   the short commit for local builds). It is what people see: boot
    #   screen, SysInf, the 0xA160 EEPROM stamp, multiboot slot headers.
    if(NOT VERSION_STRING_2)
        set(VERSION_STRING_2 "${BUILD_COMMIT}")
    endif()
    if(NOT BRASS_VERSION)
        set(BRASS_VERSION "${BUILD_COMMIT}")
    endif()
    # BRASS_VERSION is stored in 16-byte flash fields (0xA160 stamp, multiboot
    # slot header). Truncate to 15 chars (leaving room for the null terminator)
    # to prevent flash sector corruption.
    string(LENGTH "${BRASS_VERSION}" _brass_ver_len)
    if(_brass_ver_len GREATER 15)
        string(SUBSTRING "${BRASS_VERSION}" 0 15 BRASS_VERSION)
        message(WARNING "BRASS_VERSION truncated to 15 characters: '${BRASS_VERSION}'")
    endif()
    # The UART hello (0x0515) carries a 16-byte version field: author plus the
    # Fusion version, e.g. "Brass @ v7.0.0". Drop the spaces around '@' if a
    # longer version needs the room; never truncate, as the vX.Y.Z is the part
    # host tools need.
    set(HELLO_VERSION_STRING "")
    foreach(_sep " @ " "@ " "@")
        set(_hello "${AUTHOR_STRING_2}${_sep}${VERSION_STRING_2}")
        string(LENGTH "${_hello}" _hello_len)
        if(_hello_len LESS_EQUAL 15)
            set(HELLO_VERSION_STRING "${_hello}")
            break()
        endif()
    endforeach()
    if(NOT HELLO_VERSION_STRING)
        message(FATAL_ERROR "UART hello version '${AUTHOR_STRING_2}@${VERSION_STRING_2}' exceeds 15 characters")
    endif()
    if(NOT EDITION_STRING)
        set(EDITION_STRING "Custom")
    endif()
    if(NOT AUTHOR_STRING)
        set(AUTHOR_STRING "${AUTHOR_STRING_1}+${AUTHOR_STRING_2}")
    endif()
    if(NOT VERSION_STRING)
        # UART boot banner only; no length limit.
        set(VERSION_STRING "${BRASS_VERSION} @ ${VERSION_STRING_2}")
    endif()
    # Boot-screen upstream line, e.g. "F4HWN v7.0.0" (presets opt in).
    if(SHOW_UPSTREAM_VERSION AND NOT UPSTREAM_STRING)
        set(UPSTREAM_STRING "F4HWN ${VERSION_STRING_2}")
    endif()
else()
    if(NOT AUTHOR_STRING)
        set(AUTHOR_STRING "EGZUMER")
    endif()
    if(NOT VERSION_STRING)
        set(VERSION_STRING "NOGIT")
    endif()
endif()

if(TARGET)
    set(EXE_NAME ${TARGET})
else()
    set(EXE_NAME "firmware")
endif()

if(DEV)
    if(NOT "${TARGET}" STREQUAL "f4hwn.fusion")
        message(FATAL_ERROR "DEV is only supported for the Fusion target")
    endif()
    set(DISPLAY_VERSION_STRING_2 "${BRASS_VERSION} Dev")
else()
    set(DISPLAY_VERSION_STRING_2 "${BRASS_VERSION}")
endif()

message("EXE_NAME = " ${EXE_NAME})
message("Development build = " ${DEV})

add_executable(${EXE_NAME})

add_subdirectory(Drivers)
add_subdirectory(Middlewares)
add_subdirectory(Core)
add_subdirectory(App)

target_link_libraries(${EXE_NAME} Core App)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(PRINTF_FORMAT_CHECK_ARGS
    --source-root "${CMAKE_SOURCE_DIR}/App"
)
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    list(APPEND PRINTF_FORMAT_CHECK_ARGS --define DEBUG)
endif()
add_custom_target(check_printf_formats
    COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_SOURCE_DIR}/cmake/check_printf_formats.py"
            ${PRINTF_FORMAT_CHECK_ARGS}
    DEPENDS "${CMAKE_SOURCE_DIR}/cmake/check_printf_formats.py"
    COMMENT "Validating minimal printf formats"
    VERBATIM
)
add_dependencies(${EXE_NAME} check_printf_formats)

target_compile_definitions(${EXE_NAME} PRIVATE $<$<CONFIG:Debug>:DEBUG>)
target_link_libraries(${EXE_NAME} ${TOOLCHAIN_LINK_LIBRARIES})

if(ENABLE_LTO)
    # LTO runs at link time: the link step needs -flto too, or GCC falls back
    # to an implicit, serial LTO driven by the link-line options only.
    target_compile_options(${EXE_NAME} PRIVATE -flto=auto)
    target_link_options(${EXE_NAME} PRIVATE -flto=auto)
    # The multiboot RAM stub must stay a plain object: check_mb_ramfunc.cmake
    # inspects its .MBRamFunc input section in the map, and LTO would merge
    # it into an ltrans unit.
    set_source_files_properties(${CMAKE_SOURCE_DIR}/App/driver/mb_flash.c
        PROPERTIES COMPILE_OPTIONS "-fno-lto")
endif()

# Generate map file
target_link_options(${EXE_NAME} PRIVATE "-Wl,-Map=${EXE_NAME}.map")

# Add the map file to the list of files to be removed with 'clean' target
set_target_properties(${EXE_NAME} PROPERTIES ADDITIONAL_CLEAN_FILES ${EXE_NAME}.map)

# Force linker to ignore RWX segment warning even if cache exists
target_link_options(${EXE_NAME} PRIVATE -Wl,--no-warn-rwx-segment)

# ENABLE_NO_HEAP: no malloc/sbrk is linked (libc is discarded in py32f071xb.ld),
# so the reserved heap is dead weight. Zero it to reclaim ~512 B of RAM. This is
# a global toolchain optimization, independent of multiboot. The linker script
# reads __min_heap_size when defined, else keeps its 0x200 default.
if(ENABLE_NO_HEAP)
    target_link_options(${EXE_NAME} PRIVATE "-Wl,--defsym=__min_heap_size=0")
endif()

# Firmware assets: the GNU build-id (MD5 of the linked output) ties the asset
# pack to this exact build. The linker script keeps the note in FLASH.
if(ENABLE_FEAT_F4HWN_FW_ASSETS)
    target_link_options(${EXE_NAME} PRIVATE "-Wl,--build-id=md5")
endif()

# -----------------------------------
#  Post build processing
#

# The restore stub executes while application flash is unavailable. Reject an
# overlay build if the linked stub branches outside its RAM section or if its
# input section refers to any external code/data. This is deliberately a hard
# build gate: either condition could make a restore unrecoverable without DFU.
if(ENABLE_FEAT_F4HWN_MULTIBOOT_OVERLAY)
    add_custom_command(
        TARGET ${EXE_NAME}
        POST_BUILD
        COMMAND ${CMAKE_COMMAND}
                "-DOBJDUMP=${CMAKE_OBJDUMP}"
                "-DELF=$<TARGET_FILE:${EXE_NAME}>"
                "-DMAP=${CMAKE_CURRENT_BINARY_DIR}/${EXE_NAME}.map"
                "-DBINARY_DIR=${CMAKE_CURRENT_BINARY_DIR}"
                -P "${CMAKE_SOURCE_DIR}/cmake/check_mb_ramfunc.cmake"
        COMMENT "Checking multiboot RAM stub isolation"
        VERBATIM
    )
endif()

# Generate .bin file
if(ENABLE_FEAT_F4HWN_FW_ASSETS)
    # The firmware image (.image.bin) leaves out the .fw_assets section, which
    # becomes the asset pack (.assets.bin). The release .bin is the package of
    # both, flashed by UV Studio (image through the bootloader, then the pack).
    add_custom_command(
        TARGET ${EXE_NAME}
        POST_BUILD
        COMMAND ${CMAKE_OBJCOPY} -O binary -R .fw_assets ${EXE_NAME}.elf ${EXE_NAME}.image.bin
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/cmake/pack_fw_assets.py"
                --elf ${EXE_NAME}.elf
                --image ${EXE_NAME}.image.bin
                --pack ${EXE_NAME}.assets.bin
                --out ${EXE_NAME}.bin
        COMMENT "Generating .bin file (firmware image + asset pack)"
        VERBATIM
    )
else()
    add_custom_command(
        TARGET ${EXE_NAME}
        POST_BUILD
        COMMAND ${CMAKE_OBJCOPY} -O binary ${EXE_NAME}.elf ${EXE_NAME}.bin
        COMMENT "Generating .bin file"
    )
endif()

if(DEV)
    add_custom_command(
        TARGET ${EXE_NAME}
        POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${CMAKE_CURRENT_BINARY_DIR}/${EXE_NAME}.bin"
                "${CMAKE_SOURCE_DIR}/archive/f4hwn.fusion.development.bin"
        COMMENT "Preparing archive/f4hwn.fusion.development.bin"
    )
endif()

# Generate .hex file
add_custom_command(
    TARGET ${EXE_NAME}
    POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O ihex -R .fw_assets ${EXE_NAME}.elf ${EXE_NAME}.hex
    COMMENT "Generating .hex file"
)

# Generate .uf2 file (requires python available in build container)
# Brass: not with firmware assets. The .bin is then the image + asset pack
# package, and a UF2 flasher would put the pack in internal flash and never
# write the asset zone (blank fonts and menus). Those builds go through UV Studio.
if(NOT ENABLE_FEAT_F4HWN_FW_ASSETS)
    add_custom_command(
        TARGET ${EXE_NAME}
        POST_BUILD
        COMMAND python ${CMAKE_SOURCE_DIR}/tools/UF2/uf2conv.py -c -b 0x08002800 -o ${EXE_NAME}.uf2 ${EXE_NAME}.bin
        COMMENT "Generating .uf2 file"
    )
endif()

# Pack
# TODO: Incorparate venv?
# if(ENABLE_FEAT_F4HWN)
#     add_custom_command(
#         TARGET ${EXE_NAME}
#         POST_BUILD
#         COMMAND python ${CMAKE_SOURCE_DIR}/fw-pack.py ${TARGET_ELF} ${AUTHOR_STRING_2} ${VERSION_STRING_2} ${EXE_NAME}.packed.bin
#         COMMENT "Generating packed binary"
#     )
# else()
#     add_custom_command(
#         TARGET ${EXE_NAME}
#         POST_BUILD
#         COMMAND python ${CMAKE_SOURCE_DIR}/fw-pack.py ${TARGET_ELF} ${AUTHOR_STRING} ${VERSION_STRING} ${EXE_NAME}.packed.bin
#         COMMENT "Generating packed binary"
#     )
# endif()
