# cc: the C compiler of Piux

`cc` compiles one C file into an i386 ELF32 executable, on Piux itself. It is
written in the C subset it understands, so it compiles itself (bootstrap).

```bash
cc input.c -o output     # default output: a.out
./output
```

The shell starts `cc` from `/usr/bin` like any program. Arguments are passed as
one string; `cc` reads up to 511 bytes of it, and the shell passes at most 255.

## Language

Supported:

- types `int`, `char`, `void` (an `int` for functions), pointers to any depth;
- fixed-size arrays of `int` or `char` (local or global), `[]` parameters;
- global variables, with an optional initializer: numbers, characters, string
  literals (as pointers), and brace lists for arrays; `char name[] = "text"`;
  without an initializer they start at zero;
- local variables, with an optional initializer for scalars;
- `enum [tag] { A, B = 5, C };` at file level: each name is a numeric constant;
- `sizeof(type)` and `sizeof(variable)`;
- functions with parameters, prototypes (`int f(int a);`), `(void)` parameter lists;
- statements: blocks, expression statements, `if`/`else`, `while`, `do`/`while`,
  `for`, `switch` with `case` and `default`, `break`, `continue`, `return`;
- expressions: assignment `=`, the compound assignments `+= -= *= /= %= &= |=
  ^= <<= >>=`, the conditional `?:`, `||`, `&&`, `|`, `^`, `&`, `==`, `!=`, `<`,
  `>`, `<=`, `>=`, `<<`, `>>`, `+`, `-`, `*`, `/`, `%`, unary `-`, `!`, `~`,
  `*`, `&`, prefix and postfix `++` and `--`, `[]`, calls, parentheses; pointer
  arithmetic with `+`, `-` and the compound forms;
- literals: decimal and `0x` hexadecimal numbers, character literals, string
  literals with the escapes `\n \t \r \0 \\ \' \"`;
- `#include "file"`: looked up as given, then in `/usr/include/`;
  `#include <file>` looks only in `/usr/include/`. A file is included only once;
- `#define NAME number`: numeric macros, optionally negative;
- comments `/* */` and `//`;
- `__syscall(n, a, b, c)`: an intrinsic that executes `int 0x80` with EAX = n,
  EBX = a, ECX = b, EDX = c and returns EAX.

`switch` cases take a number or a character, optionally negative.

Not supported (yet): `struct`, `union`, `typedef`, `float`, local array
initializers, `sizeof` of an expression (only of a type or a variable),
`enum` inside functions, function pointers, pointer difference, and macros with
arguments. Argument types are not checked: an
`int` may be passed where a pointer is expected.

Calling convention (cdecl): the caller pushes the arguments in a block, the
first at the lowest address; the callee finds parameter `i` at `[ebp + 8 + 4*i]`
and the caller removes the arguments after the call.

Calls to a function must come after its definition or prototype, because the
return type of an unknown function is taken to be `int`.

`/usr/include/stdio.h` gives `putchar` and `puts` on top of `piux.h`:

```c
#include <stdio.h>

int main() {
    puts("Hello from Piux");
    return 0;
}
```

`printf` is available in `stdio.h`, with the conversions `%d` (decimal), `%x`
(hexadecimal), `%s` (string), `%c` (character) and `%%`:

```c
#include <stdio.h>

int main() {
    printf("%d %s %x\n", 42, "hi", 255);
    return 0;
}
```

## Variable arguments

A function declared with `...` takes any number of extra arguments after its
fixed parameters:

```c
int sum(int count, ...) {
    int *ap = __va_start();   /* address of the first extra argument */
    int total = 0;
    int i;
    for (i = 0; i < count; i = i + 1) {
        total = total + *ap;
        ap = ap + 1;          /* each argument takes one 4-byte slot */
    }
    return total;
}
```

`__va_start()` is valid only in a function with `...`. Every argument is one
4-byte slot: `int`, `char` and pointers alike.

## Limits

- The program is at most 256 KiB: the kernel loader reads the whole file.
- Source files, identifiers, labels, functions and macros are bounded by static
  tables (for example 256 KiB of source, 1024 functions). Exceeding a limit
  stops `cc` with an error, it does not corrupt memory.
- Errors print `file:line: error: message`; `cc` exits with status 1.

## Program layout

The executable is `ET_EXEC` for i386, with up to four segments:

| Segment | Address | Contents |
|---------|---------|----------|
| code | `0x80000000` | ELF header, startup stub, functions |
| strings | `0x81000000` | string literals (read-only) |
| globals | `0x82000000` | initialized global variables |
| zeroed globals | `0x83000000` | the other global variables; the heap starts after them |

The stub calls `main`, then exits with its return value (syscall 8).
Arguments are not passed to `main`: read them with `sys_getargs_n(buf, size)`
from `piux.h`, that is `__syscall(27, buf, size, 0)`. With size 0 the kernel
copies at most 128 bytes, as it did before the size existed.

The heap ends 64 KiB below the stack, so a program has about 15 MiB of it.

## The C library: `piux.h`

`/usr/include/piux.h` is the library of Piux programs. It is a single header,
written in the same subset, so cc compiles it along with the program:

```c
#include "piux.h"

int main() {
    put_str(1, "hello\n");
    return 0;
}
```

It provides: `sys_read`, `sys_write`, `sys_open`, `sys_close`, `sys_unlink`,
`sys_getargs`, `sys_getargs_n`, `sys_brk`, `sys_sleep`, `sys_exit`; `str_len`,
`str_eq`, `str_copy`, `mem_copy`, `mem_zero`; `write_all`, `put_str`,
`put_char`, `put_int`; `alloc`; `read_file`, `write_file`.
Constants: `PX_READ`, `PX_WRITE`, `PX_CREATE` for `sys_open` flags.

`alloc(n)` returns memory that is never freed. When there is no more it prints
`out of memory` and ends the program with status 1. It takes the memory from the kernel as it goes (`SYS_BRK`, 64 KiB at a
time), so a program that does not use it pays nothing.

## Dynamic memory and time: `stdlib.h`, `unistd.h`

```c
#include <stdlib.h>
#include <unistd.h>

int main() {
    char *buffer = malloc(100000);
    if (buffer == 0) return 1;
    buffer = realloc(buffer, 200000);
    free(buffer);
    sleep(1);                 /* seconds; usleep() takes microseconds */
    return 0;
}
```

- `malloc`, `calloc`, `realloc` and `free` merge free neighbours and give the
  end of the heap back to the kernel when 128 KiB or more of it are free.
  They return 0 when memory is exhausted. Pointers are `char *`.
- `sbrk(n)` moves the end of the heap and returns the old one, or -1; `brk(end)`
  returns 0 or -1. They can be mixed with `alloc` and `malloc`, which notice that
  the break has moved.
- `sleep` and `usleep` block the program without using the CPU. `usleep` counts
  whole milliseconds, rounding up.

`/usr/share/cc/heap_test.c` exercises all of them.

## Notes on the file system

The ext2 driver cannot shrink a file, so `write_file` unlinks the old file and
writes the new one in a single call. Build the output in memory first.

## Building and bootstrapping

- `make build/x86/user/cc.elf` builds the seed compiler with gcc (`-fwrapv
  -fno-builtin`, see `arch/x86/Makefile.mk`).
- `make install-user-programs` installs `/usr/bin/cc`, `/usr/include/piux.h`,
  the source `/usr/share/cc/cc.c` and examples in `/usr/share/cc/`.
- Bootstrap check: `cc cc.c -o cc2`, then `./cc2 cc.c -o cc3`, then
  `./cc3 cc.c -o cc4`. The files `cc2`, `cc3` and `cc4` are identical.

## Sources

- `user/cc/cc.c`: the compiler (lexer, parser, code generator, ELF writer).
- `user/libc/piux.h`: the library.
- `user/libc/start.S`: startup and syscall gate for the gcc build only.
- `user/cc/examples/`: example programs installed with the system.
- `user/cc/host/host_sys.c`: test-only syscall translation to run `cc` on
  Linux (`gcc -m32 -std=gnu11 -fwrapv -fno-builtin -Wno-int-conversion -iquote
  user/libc user/cc/cc.c user/cc/host/host_sys.c`). Programs built this way do not run on Linux: they
  use the Piux syscall numbers.
