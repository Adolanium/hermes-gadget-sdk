# ESP-IDF application for Hermes Gadget devices (ESP-IDF 5.3+; built with 6.1).
#   idf.py set-target esp32s3
#   idf.py menuconfig      # "Hermes Gadget" menu: board, pins, Wi-Fi, server
#   idf.py build flash monitor
cmake_minimum_required(VERSION 3.16)

# The portable device core is shared with the desktop simulator.
set(EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/../core")

# The two build paths use different esp_codec_dev versions.
set(hg_use_bmgr OFF)
set(hg_bmgr_bootstrap OFF)
if(HG_USE_BMGR OR "$ENV{HG_USE_BMGR}" STREQUAL "1")
    set(hg_use_bmgr ON)
    set(ENV{HG_USE_BMGR} 1)
    list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/bmgr/deps")
    if(HG_BMGR_BOOTSTRAP)
        set(hg_bmgr_bootstrap ON)
    endif()
else()
    list(APPEND EXTRA_COMPONENT_DIRS "${CMAKE_CURRENT_LIST_DIR}/bmgr/legacy_codec")
endif()
if(hg_bmgr_bootstrap)
    set(ENV{HG_BMGR_BOOTSTRAP} 1)
else()
    unset(ENV{HG_BMGR_BOOTSTRAP})
endif()

set(hg_generated_dir "${CMAKE_CURRENT_LIST_DIR}/components/gen_bmgr_codes")
set(hg_generated_defaults "${hg_generated_dir}/board_manager.defaults")
if(hg_use_bmgr AND NOT hg_bmgr_bootstrap)
    if(NOT EXISTS "${hg_generated_defaults}")
        message(FATAL_ERROR "BMGR configuration is missing. Run idf.py bmgr -b esp_mosaico before building.")
    endif()
    if(NOT SDKCONFIG_DEFAULTS)
        set(SDKCONFIG_DEFAULTS "$ENV{SDKCONFIG_DEFAULTS}")
    endif()
    # Keep app defaults first and the Hermes profile last, even when the
    # idf.py BMGR extension has already inserted its defaults.
    set(hg_app_defaults "${CMAKE_CURRENT_LIST_DIR}/sdkconfig.defaults")
    list(REMOVE_ITEM SDKCONFIG_DEFAULTS sdkconfig.defaults "${hg_app_defaults}"
         components/gen_bmgr_codes/board_manager.defaults "${hg_generated_defaults}")
    list(PREPEND SDKCONFIG_DEFAULTS "${hg_app_defaults}" "${hg_generated_defaults}")
else()
    list(APPEND EXCLUDE_COMPONENTS gen_bmgr_codes)
    # A locally installed idf.py BMGR extension can inject these before CMake.
    foreach(hg_defaults_var IN ITEMS SDKCONFIG_DEFAULTS ENV{SDKCONFIG_DEFAULTS})
        if(DEFINED ${hg_defaults_var})
            if(hg_defaults_var STREQUAL "SDKCONFIG_DEFAULTS")
                set(hg_input_defaults "${SDKCONFIG_DEFAULTS}")
            else()
                set(hg_input_defaults "$ENV{SDKCONFIG_DEFAULTS}")
            endif()
            list(REMOVE_ITEM hg_input_defaults components/gen_bmgr_codes/board_manager.defaults "${hg_generated_defaults}")
            set(${hg_defaults_var} "${hg_input_defaults}")
        endif()
    endforeach()
endif()

# ESP32-P4 boards bring Wi-Fi through the ESP32-C6 companion via
# esp_wifi_remote, whose Kconfig does `orsource ./idf_v$ESP_IDF_VERSION/...`.
# If ESP_IDF_VERSION is unset the slave-target choice never parses and the
# build dies with `#error "Unknown Slave Target"`. idf.py/export.sh do not
# always export it, so derive major.minor from IDF_PATH/version.txt before
# Kconfig runs. The regex below accepts the leading `v` in tags such as v6.1.0.
if(NOT DEFINED ENV{ESP_IDF_VERSION} AND DEFINED ENV{IDF_PATH})
    set(_hg_idf_ver "")
    foreach(_hg_vf "$ENV{IDF_PATH}/version.txt")
        if(EXISTS "${_hg_vf}")
            file(READ "${_hg_vf}" _hg_vtxt)
            string(REGEX MATCH "v([0-9]+\\.[0-9]+)" _hg_m "${_hg_vtxt}")
            if(_hg_m)
                set(_hg_idf_ver "${CMAKE_MATCH_1}")
            endif()
        endif()
    endforeach()
    if(_hg_idf_ver)
        set(ENV{ESP_IDF_VERSION} "${_hg_idf_ver}")
    endif()
endif()

# The firmware version: reported to Hermes and written into the image, where
# `hermes gadget update` reads it. Override with -DPROJECT_VER=...
if(NOT DEFINED PROJECT_VER)
    set(PROJECT_VER "0.7.0")
endif()

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
if(hg_use_bmgr)
    idf_build_set_property(DEPENDENCIES_LOCK "${CMAKE_BINARY_DIR}/dependencies.lock")
    if(NOT hg_bmgr_bootstrap)
        idf_build_set_property(MINIMAL_BUILD ON)
    endif()
endif()
if(gen_bmgr_codes IN_LIST EXCLUDE_COMPONENTS)
    # Keep the generated manifest out of component discovery as well.
    idf_build_set_property(EXTRA_COMPONENT_EXCLUDE_DIRS "${hg_generated_dir}" APPEND)
endif()
project(hermes_gadget)

if(hg_bmgr_bootstrap)
    return()
endif()
if(hg_use_bmgr AND NOT (CONFIG_HG_USE_BMGR AND CONFIG_ESP_BOARD_NAME STREQUAL "esp_mosaico"))
    message(FATAL_ERROR "Use boards/esp-mosaico/bmgr.defaults and run idf.py bmgr -b esp_mosaico for the BMGR build.")
elseif(NOT hg_use_bmgr AND CONFIG_HG_USE_BMGR)
    message(FATAL_ERROR "The BMGR profile requires -DHG_USE_BMGR=1.")
endif()

# Stop when a defaults line didn't reach the generated sdkconfig (a typo, an
# option for another chip, an unmet dependency, or an sdkconfig left over from
# an older checkout). PlatformIO runs this configure step too.
idf_build_get_property(hg_python PYTHON)
idf_build_get_property(hg_sdkconfig SDKCONFIG)
idf_build_get_property(hg_defaults SDKCONFIG_DEFAULTS)
execute_process(
    COMMAND ${hg_python} ${CMAKE_CURRENT_LIST_DIR}/tools/check_config.py
            --sdkconfig ${hg_sdkconfig} --defaults "${hg_defaults}" --root ${CMAKE_CURRENT_LIST_DIR}
    RESULT_VARIABLE hg_config_check)
if(NOT hg_config_check EQUAL 0)
    message(FATAL_ERROR "The generated sdkconfig doesn't match its defaults (see above).")
endif()
