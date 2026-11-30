# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
# A program outside the repository's own build: the library added with add_subdirectory, run against the simulator.
cmake_minimum_required(VERSION 3.21)
project(bust4_host_demo LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(BUST4_SIM ON CACHE BOOL "" FORCE)  # the simulated gate; a real program would open a serial port instead
add_subdirectory(../.. bust4)

add_executable(host-demo main.cpp)
target_link_libraries(host-demo PRIVATE bust4_roles bust4_sim)
target_compile_options(host-demo PRIVATE -Wall -Wextra -Werror)
