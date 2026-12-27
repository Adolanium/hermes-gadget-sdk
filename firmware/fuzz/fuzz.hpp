#pragma once

#include <cstdio>
#include <cstdlib>

// A property the target guarantees for every input. Unlike assert it holds in release builds too.
#define FUZZ_CHECK(cond)                                                  \
  do {                                                                    \
    if (!(cond)) {                                                        \
      std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #cond);     \
      std::abort();                                                       \
    }                                                                     \
  } while (0)
