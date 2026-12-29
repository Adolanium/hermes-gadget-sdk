# Host build: the portable core, the simulator library and the unit tests.
# The ESP32 firmware has its own ESP-IDF project in esp32/.
cmake_minimum_required(VERSION 3.16)
project(hermes_gadget_firmware CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Checks for the host build: memory errors and undefined behaviour stop the program
# (docs/development.md#sanitizers-and-fuzzing). GCC and Clang.
option(HG_SANITIZE "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(HG_FUZZ "Build the libFuzzer targets (Clang with libFuzzer; turns HG_SANITIZE on)" OFF)
if(HG_SANITIZE OR HG_FUZZ)
  if(MSVC)
    message(FATAL_ERROR "HG_SANITIZE and HG_FUZZ need GCC or Clang")
  endif()
  # float-cast-overflow is not part of "undefined": a server's number too large for an integer.
  # The core has no RTTI, which the vptr check needs.
  add_compile_options(-fsanitize=address,undefined,float-cast-overflow -fno-sanitize=vptr -fno-sanitize-recover=all -fno-omit-frame-pointer -g)
  add_link_options(-fsanitize=address,undefined,float-cast-overflow)
endif()
if(HG_FUZZ)
  if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    message(FATAL_ERROR "HG_FUZZ needs Clang with libFuzzer (-DCMAKE_CXX_COMPILER=clang++); Apple's has none")
  endif()
  add_compile_options(-fsanitize=fuzzer-no-link)
endif()

add_subdirectory(core)

# Shared library loaded by the Python simulator host (hermes-gadget sim).
add_library(hgsim SHARED sim/src/hgsim.cpp)
target_include_directories(hgsim PUBLIC sim/include)
target_link_libraries(hgsim PRIVATE hg_core)
set_target_properties(hgsim PROPERTIES CXX_VISIBILITY_PRESET hidden)
if(MSVC)
  target_compile_options(hgsim PRIVATE /utf-8)
  # Keep the DLL next to the build root regardless of configuration.
  foreach(cfg Debug Release RelWithDebInfo MinSizeRel)
    string(TOUPPER ${cfg} CFG)
    set_target_properties(hgsim PROPERTIES RUNTIME_OUTPUT_DIRECTORY_${CFG} ${CMAKE_BINARY_DIR}/bin)
  endforeach()
endif()

option(HG_BUILD_TESTS "Build the core unit tests" ON)
if(HG_BUILD_TESTS)
  enable_testing()
  add_executable(hg_core_tests tests/main.cpp tests/test_basics.cpp tests/test_app.cpp tests/test_timer.cpp tests/test_face.cpp tests/test_ring.cpp tests/test_clock_face.cpp tests/test_widget_face.cpp tests/test_qr.cpp tests/test_i18n.cpp tests/test_power.cpp tests/test_ws185.cpp tests/test_axs5106.cpp tests/test_speaker_pa.cpp tests/test_speaker_queue.cpp tests/test_speaker_underruns.cpp tests/test_band_flush.cpp tests/test_frame_stats.cpp tests/test_shared_reply.cpp tests/test_tag_scanner.cpp tests/test_battery_curve.cpp tests/test_mic_power.cpp tests/test_wifi_retry.cpp tests/test_wifi_power.cpp tests/test_wifi_pick.cpp tests/test_wifi_fast.cpp tests/test_wifi_networks.cpp tests/test_ws_link.cpp tests/test_link_diag.cpp tests/test_log_ring.cpp tests/test_tailnet_watch.cpp tests/test_i2c_scan.cpp tests/test_qmi8658.cpp tests/test_bmi270.cpp tests/test_pcf85063.cpp tests/test_rx8130.cpp tests/test_camera_rgb565.cpp tests/test_cores3_control.cpp tests/test_camera_hal.cpp drivers/axp2101.cpp drivers/cores3.cpp drivers/sticks3.cpp drivers/stopwatch.cpp drivers/stc8_battery.cpp drivers/qmi8658.cpp drivers/bmi270.cpp drivers/pcf85063.cpp drivers/rx8130.cpp)
  target_include_directories(hg_core_tests PRIVATE drivers)
  target_sources(hg_core_tests PRIVATE tests/test_cardputer.cpp tests/test_cores3_panel.cpp tests/test_touch_delivery.cpp)
  target_sources(hg_core_tests PRIVATE drivers/bq27220.cpp)
  target_sources(hg_core_tests PRIVATE tests/test_relay.cpp tests/test_link_policy.cpp tests/test_relay_link.cpp tests/test_link_transport.cpp)
  target_compile_definitions(hg_core_tests PRIVATE HG_RELAY_VECTORS="${CMAKE_CURRENT_SOURCE_DIR}/../docs/relay-vectors.json")
  target_sources(hg_core_tests PRIVATE tests/test_power_key.cpp)
  target_link_libraries(hg_core_tests PRIVATE hg_core)
  if(MSVC)
    target_compile_options(hg_core_tests PRIVATE /utf-8)
  endif()
  add_test(NAME hg_core_tests COMMAND hg_core_tests)

  # Compile the real board factory: source-pattern checks cannot catch a
  # missing color-order setting inherited from LcdConfig's default.
  add_executable(hg_cores3_board_tests tests/main.cpp tests/test_cores3_board.cpp esp32/main/board.cpp)
  target_include_directories(hg_cores3_board_tests PRIVATE tests/cores3 esp32/main drivers)
  if(MSVC)
    target_compile_options(hg_cores3_board_tests PRIVATE /utf-8)
  endif()
  add_test(NAME hg_cores3_board_tests COMMAND hg_cores3_board_tests)

  add_executable(hg_ws146_board_tests tests/main.cpp tests/test_ws146_board.cpp esp32/main/board.cpp)
  target_include_directories(hg_ws146_board_tests PRIVATE tests/ws146 esp32/main drivers)
  add_test(NAME hg_ws146_board_tests COMMAND hg_ws146_board_tests)

  # The CJK font's tests, against a core built with it (docs/cjk.md), whatever HG_CJK_FONT says.
  hg_core_library(hg_core_cjk ON)
  # test_i18n.cpp too: Chinese and Japanese are offered only with the font, so only here are
  # their tables checked (complete, in the font, fitting where the English fits).
  add_executable(hg_cjk_tests tests/main.cpp tests/test_cjk.cpp tests/test_i18n.cpp)
  target_link_libraries(hg_cjk_tests PRIVATE hg_core_cjk)
  if(MSVC)
    target_compile_options(hg_cjk_tests PRIVATE /utf-8)
  endif()
  add_test(NAME hg_cjk_tests COMMAND hg_cjk_tests)

  # TailTiny's Noise channel AEAD (esp32/components/TAILTINY.md) against RFC 8439. The vendored
  # C uses GCC builtins, so not on MSVC.
  if(NOT MSVC)
    enable_language(C)
    set(HG_WG_REFC esp32/components/wireguard_lwip/src/crypto/refc)
    add_executable(hg_tailtiny_tests tests/main.cpp tests/test_tailtiny_aead.cpp
      ${HG_WG_REFC}/chacha20poly1305.c ${HG_WG_REFC}/chacha20.c ${HG_WG_REFC}/poly1305-donna.c
      esp32/components/wireguard_lwip/src/crypto.c)
    target_include_directories(hg_tailtiny_tests PRIVATE ${HG_WG_REFC} esp32/components/tailtiny/src)
    add_test(NAME hg_tailtiny_tests COMMAND hg_tailtiny_tests)
  endif()
endif()

# Fuzz targets for the code that reads bytes from outside the device. Every build with tests also
# runs them over the committed seeds, whatever the compiler; HG_FUZZ makes hg_fuzz_<name> to fuzz.
if(HG_BUILD_TESTS OR HG_FUZZ)
  foreach(target json frames app)
    add_library(hg_fuzz_${target}_code OBJECT fuzz/fuzz_${target}.cpp)
    target_link_libraries(hg_fuzz_${target}_code PUBLIC hg_core)
    if(MSVC)
      target_compile_options(hg_fuzz_${target}_code PRIVATE /utf-8)
    endif()
    if(HG_BUILD_TESTS)
      add_executable(hg_replay_${target} fuzz/replay.cpp $<TARGET_OBJECTS:hg_fuzz_${target}_code>)
      target_link_libraries(hg_replay_${target} PRIVATE hg_core)
      add_test(NAME hg_fuzz_${target}_seeds COMMAND hg_replay_${target} ${CMAKE_CURRENT_SOURCE_DIR}/fuzz/seeds/${target})
    endif()
    if(HG_FUZZ)
      add_executable(hg_fuzz_${target} $<TARGET_OBJECTS:hg_fuzz_${target}_code>)
      target_link_libraries(hg_fuzz_${target} PRIVATE hg_core)
      target_link_options(hg_fuzz_${target} PRIVATE -fsanitize=fuzzer)
      if(APPLE)
        target_sources(hg_fuzz_${target} PRIVATE fuzz/mac_options.cpp)
      endif()
    endif()
  endforeach()
endif()
