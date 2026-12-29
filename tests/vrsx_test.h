/* SPDX-License-Identifier: MIT */
#ifndef VRSX_TEST_H
#define VRSX_TEST_H

#include <stdio.h>
#include <stdlib.h>

#define VRSX_CHECK(expr)                                                      \
    do {                                                                      \
        if (!(expr)) {                                                        \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);  \
            exit(1);                                                          \
        }                                                                     \
    } while (0)

#endif /* VRSX_TEST_H */
