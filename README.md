# prf: a small function debugger

A command-line debugger for Linux on x86-64, written in C with `ptrace`. Give it a program and the name of a function, and it prints the arguments and the return value of every call to that function while the program runs. The program needs no changes.

Built by Ariel Adler ([Ari-9220](https://github.com/Ari-9220)) and Gil ([Gil-Shahar](https://github.com/Gil-Shahar)) for the Computer Organization and Programming course at the Technion (spring 2026).

## Example

```
$ make
$ ./prf factorial 1 examples/demo
PRF:: symbol address is 0x40111E
PRF:: run #1 called with (4):
PRF::     entered recursive call with (3)
PRF::     entered recursive call with (2)
PRF::     entered recursive call with (1)
PRF::   call to function returned with 24
```

Usage: `./prf <function> <number of parameters> <program> [program arguments]`

`make test` checks the debugger on the demo program.

## How it works

1. **Finding the function:** it reads the ELF file's symbol table to get the function's address.
2. **Setting a breakpoint:** it starts the program under `ptrace` and replaces the first byte of the function with `int3` (`0xCC`), which stops the program when it gets there.
3. **Reading the arguments:** at the stop, it reads the arguments from the registers and the return address from the stack, and sets a second breakpoint at the return address.
4. **Continuing:** it puts the original byte back, runs a single instruction, and sets the breakpoint again for the next call.
5. **Recursion:** inner calls return to the same code, so it compares the stack pointer to recognize when the outermost call has returned.

## Limitations

- The program must have a symbol table and a fixed address: compile it with `gcc -no-pie` and do not strip it.
- Up to 6 parameters, all read as `int`.
- In recursion, only the return value of the outermost call is printed.
- Programs with several threads are not supported.

## Credits

The course staff provided the skeleton: starting the traced program, reading the file into memory, and the outline of `main`. The ELF symbol lookup and the tracing loop are our implementation.
