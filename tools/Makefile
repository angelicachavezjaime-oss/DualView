CC ?= cc
CFLAGS ?= -O2 -g
CORE := $(wildcard ../core/*.c) ../core/vendor/monocypher.c
ALL := -std=gnu99 -Wall -Wextra $(CFLAGS)
dualview-send: dualview-send.c scene.h $(CORE) $(wildcard ../core/*.h)
	$(CC) $(ALL) -o $@ dualview-send.c $(CORE) -lpthread -lm
# the tests decode with libjpeg (Debian: libjpeg-dev)
dv_test: dv_test.c scene.h $(CORE) $(wildcard ../core/*.h)
	$(CC) $(ALL) -o $@ dv_test.c $(CORE) -ljpeg -lpthread -lm
test: dv_test
	./dv_test
clean:
	rm -f dualview-send dv_test
.PHONY: test clean
