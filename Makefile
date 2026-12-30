CC ?= cc
CPPFLAGS ?=
CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -MMD -MP
LDFLAGS ?=
LDLIBS ?= -lssh2 -lcrypto -lpthread

SOURCES = $(wildcard src/*.c) vendor/cJSON.c
OBJECTS = $(SOURCES:.c=.o)

homelab-dashboard: $(OBJECTS)
	$(CC) $(LDFLAGS) -o $@ $(OBJECTS) $(LDLIBS)

%.o: %.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -Isrc -Ivendor -c -o $@ $<

test: tests/test_main
	./tests/test_main

tests/test_main: tests/test_main.c src/metrics.c src/config.c src/util.c vendor/cJSON.c
	$(CC) $(CPPFLAGS) $(CFLAGS) -Isrc -Ivendor -o $@ $^ -lpthread

clean:
	rm -f $(OBJECTS) $(OBJECTS:.o=.d) homelab-dashboard tests/test_main

-include $(OBJECTS:.o=.d)

.PHONY: test clean
