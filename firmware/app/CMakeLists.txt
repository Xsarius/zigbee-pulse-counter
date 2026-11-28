cmake_minimum_required(VERSION 3.20.0)

# Custom board "water_counter" lives in ./boards
list(APPEND BOARD_ROOT ${CMAKE_CURRENT_SOURCE_DIR})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(water_counter)

target_sources(app PRIVATE
  src/main.c
  src/ui.c
  src/pulse.c
  src/pulse_fsm.c
  src/channel.c
  src/policy.c
  src/storage.c
  src/battery.c
  src/watchdog.c
  src/ram_boot.c
  src/zb_device.c
  src/zboss_mem_globals.c
)

target_include_directories(app PRIVATE include)

# As in the Zigbee add-on samples: keep the strong ZBOSS memory globals out of LTO.
if(CONFIG_LTO)
  set_source_files_properties(src/zboss_mem_globals.c PROPERTIES COMPILE_OPTIONS -fno-lto)
endif()
