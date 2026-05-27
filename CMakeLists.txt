# Copyright (c) 2026 henry1758f
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)

if(NOT DTC_OVERLAY_FILE)
  set(DTC_OVERLAY_FILE
    "${CMAKE_CURRENT_SOURCE_DIR}/boards/nrf54l15dk_nrf54l15_cpuapp.overlay"
    CACHE STRING "Devicetree overlay file" FORCE
  )
endif()

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(i2c-custom)

target_sources(app PRIVATE src/main.c)
