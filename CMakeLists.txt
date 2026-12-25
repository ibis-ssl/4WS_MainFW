cmake_minimum_required(VERSION 3.22)

#
# This file is generated only once,
# and is not re-generated if converter is called multiple times.
#
# User is free to modify the file as much as necessary
#

# Setup compiler settings
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)


# Define the build type
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE "Debug")
endif()

# Set the project name
set(CMAKE_PROJECT_NAME 4WS_MainFW)

# Enable compile command to ease indexing with e.g. clangd
set(CMAKE_EXPORT_COMPILE_COMMANDS TRUE)

# Core project settings
project(${CMAKE_PROJECT_NAME})
message("Build type: " ${CMAKE_BUILD_TYPE})

# Enable CMake support for ASM and C languages
enable_language(C ASM)

# Create an executable object type
add_executable(${CMAKE_PROJECT_NAME})

# Add STM32CubeMX generated sources
add_subdirectory(cmake/stm32cubemx)

# Link directories setup
target_link_directories(${CMAKE_PROJECT_NAME} PRIVATE
    # Add user defined library search paths
)

# Add sources to executable
target_sources(${CMAKE_PROJECT_NAME} PRIVATE
    # ユーザーコードはCubeMX生成先から分離し、対象ファイルを明示する。
    Application/App/app.c
    Application/App/app_led.c
    Application/App/app_buzzer.c
    Application/App/app_diagnostics.c
    Application/App/app_debug_uart.c
    Application/App/app_board_reset.c
    Application/App/app_host_rtt.c
    Application/App/app_power_features.c
    Application/App/app_update_buffer.c
    Application/App/app_power_update.c
    Application/App/app_steer_update.c
    Application/App/app_sub_update.c
    Application/App/app_monitor.c
    Application/App/app_oled_rx.c
    Application/App/app_oled_pages.c
    Application/App/app_upper_input.c
    Application/App/app_yaw.c
    Application/App/app_motor_debug.c
    Application/App/app_control.c
    Application/App/app_cm4_uart.c
    Application/Board/board_buzzer.c
    Application/Board/board_can.c
    Application/Board/board_control_timer.c
    Application/Board/board_cm4_uart.c
    Application/Board/board_spi_probe.c
    Application/Board/board_debug_uart.c
    Application/Board/board_debug_rtt.c
    Application/Board/board_gpio.c
    Application/Board/board_imu_spi.c
    Application/Board/board_oled_i2c.c
    Application/Board/board_pwm_math.c
    Application/Board/board_time.c
    Application/Board/board_user_adc.c
    Application/Device/buzzer.c
    Application/Device/imu.c
    Application/Device/oled.c
    Application/Device/orion_can.c
    Application/Device/power_board.c
    Application/Device/user_switch.c
    Application/Device/user_switch_board.c
    Application/Protocol/power_packet.c
    Application/Protocol/atlas_motor_packet.c
    Application/Protocol/cm4_uart_packet.c
    Application/Protocol/orion_telemetry.c
)

# Add include paths
target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/Application
)

# Add project symbols (macros)
target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE
    # Add user defined symbols
)

# Remove wrong libob.a library dependency when using cpp files
list(REMOVE_ITEM CMAKE_C_IMPLICIT_LINK_LIBRARIES ob)

# Add linked libraries
target_link_libraries(${CMAKE_PROJECT_NAME}
    stm32cubemx

    # Add user defined libraries
)

# Generate programming images from the same ELF used for debugging.
add_custom_command(TARGET ${CMAKE_PROJECT_NAME} POST_BUILD
    COMMAND ${CMAKE_OBJCOPY} -O binary
        $<TARGET_FILE:${CMAKE_PROJECT_NAME}>
        ${CMAKE_CURRENT_BINARY_DIR}/${CMAKE_PROJECT_NAME}.bin
    COMMAND ${CMAKE_OBJCOPY} -O ihex
        $<TARGET_FILE:${CMAKE_PROJECT_NAME}>
        ${CMAKE_CURRENT_BINARY_DIR}/${CMAKE_PROJECT_NAME}.hex
    BYPRODUCTS
        ${CMAKE_CURRENT_BINARY_DIR}/${CMAKE_PROJECT_NAME}.bin
        ${CMAKE_CURRENT_BINARY_DIR}/${CMAKE_PROJECT_NAME}.hex
    COMMENT "Generating ${CMAKE_PROJECT_NAME}.bin and .hex"
    VERBATIM
)

# 直接書込み構成と分けて、J13更新用のスロット別アプリを生成する。
option(ATLAS_SPI "Use J15 SPI2 for Atlas control and feedback" OFF)
if(ATLAS_SPI)
    target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE ATLAS_SPI=1)
endif()
if(DEFINED ATLAS_SLOT)
    if(ATLAS_SLOT STREQUAL "0")
        set(slot_base 0x08008000)
    elseif(ATLAS_SLOT STREQUAL "1")
        set(slot_base 0x08040000)
    else()
        message(FATAL_ERROR "ATLAS_SLOT must be 0 or 1")
    endif()
    if(DEFINED ATLAS_BUILD_ID)
        set(atlas_build "${ATLAS_BUILD_ID}")
    else()
        string(TIMESTAMP atlas_build "%s" UTC)
    endif()
    target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE ATLAS_SLOT=${ATLAS_SLOT} ATLAS_BUILD=${atlas_build}U)
    target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE Bootloader/Inc)
    target_sources(${CMAKE_PROJECT_NAME} PRIVATE Application/App/app_atlas_update.c Bootloader/Src/boot_crc32c.c)
    target_link_options(${CMAKE_PROJECT_NAME} PRIVATE -Wl,--defsym=atlas_base=${slot_base})
endif()
