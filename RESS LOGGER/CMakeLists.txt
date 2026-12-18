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
set(CMAKE_PROJECT_NAME RESS_LOGGER)

# Include toolchain file
include("cmake/gcc-arm-none-eabi.cmake")

# Enable compile command to ease indexing with e.g. clangd
set(CMAKE_EXPORT_COMPILE_COMMANDS TRUE)

# Enable CMake support for ASM and C languages
enable_language(C ASM)

# Core project settings
project(${CMAKE_PROJECT_NAME})
message("Build type: " ${CMAKE_BUILD_TYPE})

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
    # Add user sources here
    Core/Src/ads1115.c
    Core/Src/ress_sensors.c
    Core/Src/ds3231.c
    Core/Src/at24c256.c
    Core/Src/usb_cdc_stdio.c
    Core/Src/at_console.c
    Core/Src/w25q16.c
    Core/Src/sd_spi.c
    Core/Src/w5500_port.c
    Core/Src/ethernet.c
    Core/Src/eth_raw.c
    Core/Src/eth_bridge.c
    Core/Src/reset_cause.c
    Core/Src/ress_util.c
    Core/Src/modbus_master.c
    Core/Src/configurable_modbus.c
    Core/Src/health.c
    Core/Src/modbus_core.c
    Core/Src/modbus_core_test.c
    Core/Src/spi_bus.c
    Core/Src/power_meter.c
    Core/Src/inverters.c
    Core/Src/relay.c
    Core/Src/datalogger.c
    Core/Src/esp_bridge.c
    Core/Src/esp_watch.c
    Core/Src/flash_queue.c
    Core/Src/settings_store.c
    Core/Src/ress_app.c
    Drivers/W5500/ioLibrary_Driver/Ethernet/W5500/w5500.c
    Drivers/W5500/ioLibrary_Driver/Ethernet/socket.c
    Drivers/W5500/ioLibrary_Driver/Ethernet/wizchip_conf.c
    Drivers/W5500/ioLibrary_Driver/Internet/DHCP/dhcp.c
)

# Add include paths
target_include_directories(${CMAKE_PROJECT_NAME} PRIVATE
    # Add user defined include paths
    Drivers/W5500/ioLibrary_Driver/Ethernet
    Drivers/W5500/ioLibrary_Driver/Ethernet/W5500
    Drivers/W5500/ioLibrary_Driver/Internet/DHCP
)

# Add project symbols (macros)
target_compile_definitions(${CMAKE_PROJECT_NAME} PRIVATE
    # Add user defined symbols
    _WIZCHIP_=W5500
)

# Add linked libraries
target_link_libraries(${CMAKE_PROJECT_NAME}
    stm32cubemx

    # Add user defined libraries
)
