// SPDX-License-Identifier: Apache-2.0
// Copyright The bust4 Authors
#pragma once
// The whole test framework: count checks, stop at the first failure.
#include <cstdlib>
#include <iostream>

inline int checks = 0;
#define CHECK(x)                                                                \
  do {                                                                          \
    checks++;                                                                   \
    if (!(x)) {                                                                 \
      std::cerr << __FILE__ << ":" << __LINE__ << " FAILED: " #x "\n";          \
      std::exit(1);                                                             \
    }                                                                           \
  } while (0)
