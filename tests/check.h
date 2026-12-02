#pragma once
// Tiny test helper (no framework needed).
// CHECK(cond) records a pass or prints the failing line, then keeps going so
// one run shows every failure. Call report() at the end of main().
#include <iostream>

static int g_passed = 0, g_failed = 0;

#define CHECK(cond)                                                            \
  do {                                                                         \
    if (cond) {                                                                \
      ++g_passed;                                                              \
    } else {                                                                   \
      ++g_failed;                                                              \
      std::cerr << "FAIL " << __FILE__ << ":" << __LINE__ << ": " #cond "\n"; \
    }                                                                          \
  } while (0)

// Prints a summary. Returns the exit code for main(): 0 if everything passed.
static int report(const char *suite) {
  std::cout << suite << ": " << g_passed << " passed, " << g_failed
            << " failed\n";
  return g_failed == 0 ? 0 : 1;
}
