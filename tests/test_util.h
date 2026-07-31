#ifndef TEST_UTIL_H
#define TEST_UTIL_H

#include <stdio.h>

static int test_failures = 0;

#define CHECK(cond)                                                          \
  do {                                                                       \
    if (!(cond)) {                                                           \
      printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                 \
      test_failures++;                                                       \
    }                                                                        \
  } while (0)

#define TEST_MAIN_END()                                                      \
  do {                                                                       \
    if (test_failures) {                                                     \
      printf("%d check(s) failed\n", test_failures);                         \
      return 1;                                                              \
    }                                                                        \
    printf("all checks passed\n");                                           \
    return 0;                                                                \
  } while (0)

#endif /* TEST_UTIL_H */
