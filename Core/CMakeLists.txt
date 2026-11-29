
add_library(Core INTERFACE)
target_include_directories(Core INTERFACE Inc)
target_link_libraries(Core INTERFACE PY32F071_Driver)
target_compile_definitions(Core INTERFACE 
    PY32F071x8 
    USE_FULL_LL_DRIVER
)

target_sources(Core INTERFACE
    Src/main.c
    Src/py32f071_it.c
    Src/system_py32f071.c
    startup_py32f071xx.s
)

if(ENABLE_K10)
    # K10 bootloader is 8 KiB: application starts at 0x08002000 (120 KiB).
    file(READ "${CMAKE_CURRENT_SOURCE_DIR}/py32f071xb.ld" K10_LD)
    string(REPLACE "ORIGIN = 0x08002800, LENGTH = 118K" "ORIGIN = 0x08002000, LENGTH = 120K" K10_LD "${K10_LD}")
    if(NOT K10_LD MATCHES "0x08002000, LENGTH = 120K")
        message(FATAL_ERROR "ENABLE_K10: could not patch the FLASH origin in py32f071xb.ld")
    endif()
    file(WRITE "${CMAKE_BINARY_DIR}/py32f071xb_k10.ld" "${K10_LD}")
    target_link_options(Core INTERFACE "-T" "${CMAKE_BINARY_DIR}/py32f071xb_k10.ld")
    # The K10 bootloader runs the PLL from HSE x3 = 48 MHz: the crystal is
    # 16 MHz, not the library default 24 MHz (which made LL compute 72 MHz and
    # every USART baud rate 1.5x too low: BLE garbled, GPS / K-port off).
    target_compile_definitions(Core INTERFACE HSE_VALUE=16000000U)
else()
    target_link_options(Core INTERFACE "-T" "${CMAKE_CURRENT_SOURCE_DIR}/py32f071xb.ld")
endif()
