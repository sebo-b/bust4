# SPDX-License-Identifier: Apache-2.0
# Copyright The bust4 Authors
add_library(bust4_link INTERFACE)
target_include_directories(bust4_link INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_features(bust4_link INTERFACE cxx_std_17)

add_library(bust4_proto STATIC
  src/proto/decode.cpp
  src/proto/desc.cpp
  src/proto/names.cpp
  src/proto/product.cpp
  src/proto/safety.cpp
)
target_link_libraries(bust4_proto PUBLIC bust4_link)
target_compile_options(bust4_proto PRIVATE -Wall -Wextra -Werror)

add_library(bust4_transport STATIC
  src/transport/blocking.cpp
  src/transport/bus.cpp
)
target_link_libraries(bust4_transport PUBLIC bust4_proto)
target_compile_options(bust4_transport PRIVATE -Wall -Wextra -Werror)

add_library(bust4_roles STATIC
  src/roles/cu.cpp
  src/roles/emulator.cpp
  src/roles/keys.cpp
  src/roles/ops.cpp
  src/roles/oxi.cpp
)
target_link_libraries(bust4_roles PUBLIC bust4_transport)
target_compile_options(bust4_roles PRIVATE -Wall -Wextra -Werror)

add_library(bust4_console STATIC
  src/console/console.cpp
  src/console/raw.cpp
  src/console/receiver.cpp
  src/console/cu.cpp
  src/console/net.cpp
  src/console/settings.cpp
)
target_link_libraries(bust4_console PUBLIC bust4_roles)
target_compile_options(bust4_console PRIVATE -Wall -Wextra -Werror)
