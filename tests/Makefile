# Linux unit tests for keeld's logic (stand-in QNX headers in stubs/).
#   make -C tests test
CC ?= gcc
CFLAGS ?= -O1 -g -Wall -Wextra -Wno-unused-function -Wno-unused-parameter -fsanitize=address,undefined
test: test_keeld
	./test_keeld
test_keeld: test_keeld.c ../qnx/keeld.c stubs/devctl.h stubs/sys/*.h
	$(CC) $(CFLAGS) -DKEEL_UNIT_TEST -Istubs -o $@ test_keeld.c -lm -lpthread
clean:
	rm -f test_keeld
.PHONY: test clean
