cmake_minimum_required(VERSION 3.21)
project(ndx VERSION 0.1.0 LANGUAGES CXX OBJCXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_package(nlohmann_json REQUIRED)

set(NDX_SOURCES
  src/ndx_ffi.cpp
  src/acquisition_backend.cpp
  src/ble/ble_gatt_backend.cpp
  src/ble/ble_observer_backend.cpp
  src/ble/ble_types.cpp
  src/rfcomm/rfcomm_backend.cpp
  src/rfcomm/rfcomm_provider.cpp
  src/usb/usb_backend.cpp
  src/usb/usb_provider.cpp
)

if(APPLE)
  list(APPEND NDX_SOURCES
    src/platform/macos/core_bluetooth_provider.mm
    src/platform/macos/io_bluetooth_provider.mm
  )
  set_source_files_properties(
    src/platform/macos/core_bluetooth_provider.mm
    src/platform/macos/io_bluetooth_provider.mm
    PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
else()
  list(APPEND NDX_SOURCES src/ble/ble_provider.cpp)
endif()

add_library(ndx SHARED ${NDX_SOURCES})

target_include_directories(ndx PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:include>
)

add_library(lsl SHARED IMPORTED)
set_target_properties(lsl PROPERTIES
  IMPORTED_LOCATION "/opt/local/lib/liblsl.dylib"
  INTERFACE_INCLUDE_DIRECTORIES "/opt/local/include"
)

target_link_libraries(ndx PUBLIC
  lsl
  nlohmann_json::nlohmann_json
)

if(APPLE)
  target_link_libraries(ndx PUBLIC
    "-framework CoreBluetooth"
    "-framework Foundation"
    "-framework IOBluetooth"
  )
else()
  message(FATAL_ERROR "libndx: unsupported platform: ${CMAKE_SYSTEM_NAME}")
endif()

include(FetchContent)
FetchContent_Declare(
  Catch2
  GIT_REPOSITORY https://github.com/catchorg/Catch2.git
  GIT_TAG        v3.5.2
)
FetchContent_MakeAvailable(Catch2)

enable_testing()

add_executable(ndx_tests
  tests/test_ble_observer_backend.cpp
  tests/test_ble_gatt_backend.cpp
  tests/test_ble_ffi.cpp
  tests/test_ble_provider.cpp
  tests/test_rfcomm_backend.cpp
  tests/test_rfcomm_ffi.cpp
  tests/test_usb_backend.cpp
  tests/test_usb_ffi.cpp
  tests/test_usb_provider.cpp
)

if(APPLE)
  target_sources(ndx_tests PRIVATE tests/test_core_bluetooth_provider.mm)
  set_source_files_properties(tests/test_core_bluetooth_provider.mm
    PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
endif()

target_compile_definitions(ndx_tests PRIVATE NDX_TESTING)

target_link_libraries(ndx_tests PRIVATE
  ndx
  Catch2::Catch2WithMain
  nlohmann_json::nlohmann_json
)

include(CTest)
include(Catch)
catch_discover_tests(ndx_tests)

if(APPLE)
  add_executable(run_ble_test tools/run_ble_test.mm)
  target_link_libraries(run_ble_test PRIVATE
    lsl
    "-framework CoreBluetooth"
    "-framework Foundation"
  )

  add_executable(run_govee tools/run_govee.mm)
  target_link_libraries(run_govee PRIVATE
    "-framework CoreBluetooth"
    "-framework Foundation"
  )

  add_executable(run_govee_observer tools/run_govee_observer.mm)
  target_link_libraries(run_govee_observer PRIVATE ndx)

  add_executable(scan_ble tools/scan_all_ble.mm)
  target_link_libraries(scan_ble PRIVATE
    "-framework CoreBluetooth"
    "-framework Foundation"
  )

  add_executable(run_muse tools/run_muse.mm)
  target_link_libraries(run_muse PRIVATE ndx)

  add_executable(discover_muse tools/discover_muse.mm)
  target_link_libraries(discover_muse PRIVATE ndx)

  add_executable(watch_muse tools/watch_muse.mm)
  target_link_libraries(watch_muse PRIVATE ndx)

  add_executable(run_zephyr tools/run_zephyr.mm)
  target_link_libraries(run_zephyr PRIVATE
    "-framework Foundation"
    "-framework IOBluetooth"
  )

  add_executable(discover_cyton tools/discover_cyton.cpp)
  target_link_libraries(discover_cyton PRIVATE ndx)
endif()