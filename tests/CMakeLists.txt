# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
foreach(t test_link test_proto test_vectors)
  add_executable(${t} ${t}.cpp)
  target_link_libraries(${t} PRIVATE bust4_proto)
  target_compile_options(${t} PRIVATE -Wall -Wextra -Werror)
endforeach()

find_package(Threads REQUIRED)
foreach(t test_transport test_sim)
  add_executable(${t} ${t}.cpp)
  target_link_libraries(${t} PRIVATE bust4_transport bust4_sim Threads::Threads)
  target_compile_options(${t} PRIVATE -Wall -Wextra -Werror)
endforeach()

add_executable(test_roles test_roles.cpp)
target_link_libraries(test_roles PRIVATE bust4_roles bust4_sim)
target_compile_options(test_roles PRIVATE -Wall -Wextra -Werror)

add_executable(test_console test_console.cpp)
target_link_libraries(test_console PRIVATE bust4_console bust4_sim)
target_compile_options(test_console PRIVATE -Wall -Wextra -Werror)

# The console behind a minimal HTTP server on the simulator: tests/test_api.py runs against it.
add_executable(console_host console_host/server.cpp)
target_link_libraries(console_host PRIVATE bust4_console bust4_sim Threads::Threads)
target_compile_options(console_host PRIVATE -Wall -Wextra -Werror)
