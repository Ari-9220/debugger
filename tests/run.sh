#!/bin/sh
# Compares the debugger's output on examples/demo with the expected calls.
# The symbol address and the "starts by pushing rbp" line depend on the compiler, so they are skipped.

check() {
    name=$1; shift
    if ./prf "$@" examples/demo | grep -E 'run #|recursive|returned' | diff - "tests/$name.expected"; then
        echo "ok - $name"
    else
        echo "FAILED - $name"; exit 1
    fi
}

check add add 2
check factorial factorial 1
