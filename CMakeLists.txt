# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
cmake_minimum_required(VERSION 3.21)
project(bust4 LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(BUST4_TESTS "Build the host tests" ${PROJECT_IS_TOP_LEVEL})
if(BUST4_TESTS)
  # Library code is built with the sanitizers too, so the tests check it, not just themselves.
  add_compile_options(-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer -g)
  add_link_options(-fsanitize=address,undefined)
endif()

option(BUST4_SIM "Build the simulator (test support, sim/)" ${BUST4_TESTS})

add_subdirectory(lib)
if(BUST4_TESTS OR BUST4_SIM)
  add_subdirectory(sim)
endif()
if(BUST4_TESTS)
  add_subdirectory(tests)
endif()
