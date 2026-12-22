CC ?= gcc
CFLAGS ?= -g -Wall -Wextra

all: prf examples/demo

prf: src/prf.c
	$(CC) $(CFLAGS) -o $@ $<

# No optimization, so that calls are not inlined, and a fixed load address
examples/demo: examples/demo.c
	$(CC) -O0 -no-pie -o $@ $<

test: all
	sh tests/run.sh

clean:
	rm -f prf examples/demo

.PHONY: all test clean
