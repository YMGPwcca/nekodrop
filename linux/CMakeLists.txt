# SPDX-License-Identifier: GPL-2.0-only
cmake_minimum_required(VERSION 3.20)
project(nekodrop_linux_p0 LANGUAGES CXX)
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  message(FATAL_ERROR "The experimental P0 target is Linux-only")
endif()
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
find_package(PkgConfig REQUIRED)
pkg_check_modules(NETTLE REQUIRED IMPORTED_TARGET nettle>=3.8)
find_package(Threads REQUIRED)
add_library(neko_linux_platform STATIC
  ../iwxradio/src/plat_linux.cpp ../iwxradio/src/crypto_linux.cpp)
target_include_directories(neko_linux_platform PUBLIC ../iwxradio/src)
target_link_libraries(neko_linux_platform PUBLIC PkgConfig::NETTLE Threads::Threads)
target_compile_options(neko_linux_platform PRIVATE -Wall -Wextra -Wpedantic -Werror)
include(CTest)
if(BUILD_TESTING)
  add_executable(neko_linux_selftest tests/platform_crypto_test.cpp)
  target_link_libraries(neko_linux_selftest PRIVATE neko_linux_platform)
  target_compile_options(neko_linux_selftest PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME linux_platform_crypto COMMAND neko_linux_selftest)
endif()
if(BUILD_TESTING)
  find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
  add_test(NAME linux_doctor_fixture COMMAND ${Python3_EXECUTABLE} -B ${CMAKE_CURRENT_SOURCE_DIR}/tests/doctor_test.py)
endif()

# P1a: isolated VFIO transport smoke test (never claims a device itself).
add_executable(neko_vfio_probe vfio_probe.cpp)
target_compile_options(neko_vfio_probe PRIVATE -Wall -Wextra -Wpedantic -Werror)
if(BUILD_TESTING)
  add_test(NAME linux_vfio_fixture COMMAND neko_vfio_probe --self-test)
endif()

# P1b: upstream RegProxy/DmaPool interfaces, with hardware writes disabled.
add_library(neko_linux_vfio STATIC vfio_adapter.cpp)
target_include_directories(neko_linux_vfio PUBLIC ../iwxradio/src)
target_compile_options(neko_linux_vfio PRIVATE -Wall -Wextra -Wpedantic -Werror)
add_executable(neko_vfio_adapter_probe vfio_adapter_probe.cpp)
target_link_libraries(neko_vfio_adapter_probe PRIVATE neko_linux_vfio)
target_compile_options(neko_vfio_adapter_probe PRIVATE -Wall -Wextra -Wpedantic -Werror)
if(BUILD_TESTING)
  add_test(NAME linux_vfio_adapter_fixture COMMAND neko_vfio_adapter_probe --self-test)
endif()

# P2a: opt-in compile/link of the actual upstream Intel core and selftests.
# Default probes are read-only. P2b boot requires an explicit CLI flag.
option(NEKO_BUILD_IWX_CORE "Build experimental Linux Intel radio core" OFF)
if(NEKO_BUILD_IWX_CORE)
  if(NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    message(FATAL_ERROR "Intel core port currently requires x86-64")
  endif()
  add_library(neko_iwx_core STATIC
    ../iwxradio/src/iwx.cpp
    ../iwxradio/src/iwx_sta.cpp
    ../iwxradio/src/wifi_sta.cpp
    ../iwxradio/src/tap_linux.cpp
    ../iwxradio/src/iwx_scan.cpp
    ../iwxradio/src/fw.cpp
    ../iwxradio/src/rx_reorder.cpp
    ../iwxradio/src/wpa3.cpp)
  target_include_directories(neko_iwx_core PUBLIC ../iwxradio/src)
  target_compile_options(neko_iwx_core PRIVATE -Wall -Wextra -Wno-address-of-packed-member)
  target_link_libraries(neko_iwx_core PUBLIC neko_linux_vfio neko_linux_platform)
  add_executable(neko_iwx_prepare iwx_prepare.cpp)
  target_link_libraries(neko_iwx_prepare PRIVATE neko_iwx_core)
  if(BUILD_TESTING)
    add_executable(neko_iwx_upstream_selftest ../iwxradio/tests/selftest.cpp)
    target_link_libraries(neko_iwx_upstream_selftest PRIVATE neko_iwx_core)
    target_compile_options(neko_iwx_upstream_selftest PRIVATE -Wno-address-of-packed-member)
    add_test(NAME linux_iwx_core_link COMMAND neko_iwx_prepare --self-test)
    add_test(NAME linux_iwx_upstream_selftest COMMAND neko_iwx_upstream_selftest)
  endif()
endif()

# Guard against conflicts between the imported BSD compatibility types and
# Linux UAPI headers, including the include order used by Arch libstdc++.
if(BUILD_TESTING)
  add_executable(neko_iwx_compat_test tests/iwx_compat_test.cpp)
  target_include_directories(neko_iwx_compat_test PRIVATE ../iwxradio/src)
  target_compile_options(neko_iwx_compat_test PRIVATE -Wall -Wextra -Werror)
  add_test(NAME linux_iwx_compat_types COMMAND neko_iwx_compat_test)
endif()

if(BUILD_TESTING)
  add_executable(neko_vfio_boot_policy_test tests/vfio_boot_policy_test.cpp)
  target_include_directories(neko_vfio_boot_policy_test PRIVATE .)
  target_compile_options(neko_vfio_boot_policy_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME linux_vfio_boot_policy COMMAND neko_vfio_boot_policy_test)
endif()

if(BUILD_TESTING)
  add_executable(neko_linux_init_test tests/linux_init_test.cpp)
  target_include_directories(neko_linux_init_test PRIVATE ../iwxradio/src)
  target_compile_options(neko_linux_init_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME linux_iwx_init_validation COMMAND neko_linux_init_test)
endif()

if(BUILD_TESTING)
  add_executable(neko_linux_radio_rx_test tests/linux_radio_rx_test.cpp)
  target_include_directories(neko_linux_radio_rx_test PRIVATE ../iwxradio/src)
  target_compile_options(neko_linux_radio_rx_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME linux_radio_rx_policy COMMAND neko_linux_radio_rx_test)
endif()

if(BUILD_TESTING)
  add_executable(neko_linux_radio_tx_test tests/linux_tx_probe_test.cpp)
  target_include_directories(neko_linux_radio_tx_test PRIVATE ../iwxradio/src)
  target_compile_options(neko_linux_radio_tx_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME linux_radio_tx_policy COMMAND neko_linux_radio_tx_test)
endif()

# Separate process boundary: the GPL-3.0-or-later OWL library is built
# independently in linux/owl, not linked into the GPL-2.0-only radio.
if(NEKO_BUILD_IWX_CORE)
  target_sources(neko_iwx_core PRIVATE awdl_link.cpp)
  target_include_directories(neko_iwx_core PRIVATE .)
  target_include_directories(neko_iwx_prepare PRIVATE .)
endif()
if(BUILD_TESTING)
  add_executable(neko_awdl_link_test tests/awdl_link_test.cpp)
  target_include_directories(neko_awdl_link_test PRIVATE . ../iwxradio/src)
  target_compile_options(neko_awdl_link_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME linux_awdl_link_policy COMMAND neko_awdl_link_test)
endif()

if(BUILD_TESTING)
  add_executable(neko_awdl_session_test tests/session_policy_test.cpp)
  target_include_directories(neko_awdl_session_test PRIVATE .)
  target_compile_options(neko_awdl_session_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME linux_awdl_session_policy COMMAND neko_awdl_session_test)
  add_test(NAME linux_airdrop_ble_policy COMMAND "${Python3_EXECUTABLE}" -I -B "${CMAKE_CURRENT_SOURCE_DIR}/awdl_ble.py" --self-test)
endif()

if(BUILD_TESTING)
  add_executable(neko_awdl_discovery_policy_test tests/discovery_policy_test.cpp)
  target_include_directories(neko_awdl_discovery_policy_test PRIVATE .)
  target_compile_options(neko_awdl_discovery_policy_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME linux_awdl_discovery_policy COMMAND neko_awdl_discovery_policy_test)
endif()

if(BUILD_TESTING)
  add_executable(neko_sta_tap_test tests/tap_linux_test.cpp ../iwxradio/src/tap_linux.cpp)
  target_include_directories(neko_sta_tap_test PRIVATE ../iwxradio/src)
  target_compile_options(neko_sta_tap_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME linux_station_tap_descriptor_policy COMMAND neko_sta_tap_test)
  add_test(NAME linux_station_profile_fixture COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/sta_session_test.py")
  add_test(NAME linux_station_regulatory_recovery_fixture COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/sta_guard_test.py")
endif()

if(BUILD_TESTING)
  add_executable(neko_mcc_policy_test tests/mcc_policy_test.cpp)
  target_include_directories(neko_mcc_policy_test PRIVATE ../iwxradio/src)
  target_compile_options(neko_mcc_policy_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME linux_mcc_reply_policy COMMAND neko_mcc_policy_test)
endif()

if(BUILD_TESTING)
  add_executable(neko_txpower_v6_test tests/txpower_v6_test.cpp)
  target_include_directories(neko_txpower_v6_test PRIVATE ../iwxradio/src)
  target_compile_options(neko_txpower_v6_test PRIVATE -Wall -Wextra -Wpedantic -Werror)
  add_test(NAME linux_txpower_v6_policy COMMAND neko_txpower_v6_test)
endif()

if(BUILD_TESTING)
  add_test(NAME linux_kernel_coexistence_inventory COMMAND "${Python3_EXECUTABLE}" -B "${CMAKE_CURRENT_SOURCE_DIR}/kernel_coex_test.py")
endif()
