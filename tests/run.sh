#!/bin/sh
# Build and run keeld's Linux unit tests (no make needed). Logic only: QNX
# scheduling behaviour is measured on the target, not here.
set -e
cd "$(dirname "$0")"
${CC:-gcc} -O1 -g -Wall -Wextra -Wno-unused-function -Wno-unused-parameter \
  -fsanitize=address,undefined -DKEEL_UNIT_TEST -Istubs -o test_keeld test_keeld.c -lm -lpthread
./test_keeld 2>/dev/null
