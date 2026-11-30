# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
# Test support: a simulated control unit and receiver. Never part of lib/.
add_library(bust4_sim STATIC sim.cpp fixtures.cpp)
target_include_directories(bust4_sim PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(bust4_sim PUBLIC bust4_proto)
target_compile_options(bust4_sim PRIVATE -Wall -Wextra -Werror)
