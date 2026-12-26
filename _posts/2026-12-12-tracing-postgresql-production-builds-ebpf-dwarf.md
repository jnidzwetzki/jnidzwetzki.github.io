---
layout: post
title: >
    Tracing PostgreSQL Production Builds with eBPF and DWARF
tags: [PostgreSQL, Performance, eBPF, Profiling]
feature-img: "assets/img/ebpf-dwarf/header.svg"
thumbnail: "assets/img/ebpf-dwarf/header_thumbnail.png"
author: jan
excerpt_separator: <!--more-->
---

Tracing PostgreSQL with [eBPF](https://ebpf.io/) is a powerful technique to understand the internals of the database. However, tracing production builds of PostgreSQL (i.e., the optimized and stripped binaries that distributions ship) can be challenging due to compiler optimizations and missing debug symbols. For a long time, my [pg-lock-tracer](https://github.com/jnidzwetzki/pg-lock-tracer) tool collection needed a debug build of PostgreSQL (i.e., a build compiled without optimizations and with debug symbols) to work properly. The [tools trace](/2023/01/11/trace-postgresql-locks-with-pg-lock-tracer.html) the locking activity of PostgreSQL in real time, for example, which locks a backend requests and is granted, and which tables it opens and closes. Without a debug build, they could not find many of the traced functions, since they are inlined or not visible in production builds. This was a huge limitation, and I started to look for ways to make it work with production builds. Since version 0.8.1, `pg-lock-tracer` has experimental support for tracing production builds using DWARF debug information (the same information that debuggers use).

<!--more-->

In this blog post, I will share what I learned and show you how to trace PostgreSQL production builds using eBPF and DWARF debug information. Along the way, we take a deep dive into how uprobes work, how the compiler changes the code of production builds, and how the DWARF debug information describes the changed code.

> <i class="fa-solid fa-circle-info" aria-hidden="true"></i> The techniques described in this blog post are not limited to PostgreSQL. They can be applied to any user-space program that is compiled with DWARF debug information. However, since I work on PostgreSQL, I will use it as an example throughout this blog post.


# Background
eBPF is a powerful technology that allows you to run sandboxed and verified programs directly in the Linux kernel. Uprobes are a feature of the Linux kernel that allows you to attach eBPF programs to user-space functions. In fact, a uprobe can be attached to any instruction of a user-space binary; it is not limited to the first instruction of a function. Typically, the eBPF program runs when a specific function is called or returns. The tools of my `pg-lock-tracer` collection use these uprobes a lot to trace the locking behavior of PostgreSQL (e.g., they record when a table is opened with a certain lock).

## eBPF and Uprobes
As described in [this previous blog post](/2026/05/08/ebpf-hw-breakpoints-postgresql.html), uprobes and uretprobes use a breakpoint instruction (`int3` on x86_64), a software interrupt that switches into the kernel, to trigger the eBPF program. The breakpoint is installed at the function entry when the uprobe/uretprobe is attached. On x86_64, `int3` is a single byte (`0xcc`), which the kernel writes over the first byte of the function's first instruction. The breakpoint is only written to the memory of the traced processes. The binary on disk stays unchanged. When the function is called, the breakpoint is triggered. For a uprobe, the eBPF program is executed immediately. For a uretprobe, the kernel replaces the return address of the function, so that the eBPF program is executed when the function returns. The eBPF program then sends the collected data through a ring buffer to the tracing tool in user space (step 3 in the figure below).

Since the breakpoint overwrites the function's first instruction, that instruction can no longer be executed in place. After the eBPF program finishes, the kernel either runs a copy of the replaced instruction in a different memory area of the process (out-of-line execution) or emulates it for certain instructions. Then, the function moves on to the next instruction, as shown in steps 4 and 5 in the figure below. The header image of this post shows such breakpoints: the amber `cc` bytes are the first bytes of four copies of `GrantLock`, replaced by uprobes.

{% include aligner_custom.html caption="A uprobe on table_open: the int3 instruction switches into the kernel, the eBPF program runs, and the replaced instruction is executed out of line before the backend continues" images="ebpf-dwarf/uprobe_flow.svg" link=true %}

### Setting Up the Uprobes
`bpftrace` is a tool that lets you write and install simple eBPF programs. If you want to trace the `table_open` function in PostgreSQL, you can use the following command:

```bash
bpftrace -e '
uprobe:/usr/lib/postgresql/17/bin/postgres:table_open 
{ 
    printf("table_open called\n"); 
}

uretprobe:/usr/lib/postgresql/17/bin/postgres:table_open 
{ 
    printf("table_open returned\n"); 
}
'
```

Each probe definition consists of the probe type (`uprobe` for the function entry, `uretprobe` for the return), the path to the binary or shared library that contains the function, and the function name. The eBPF program is defined in the curly braces. In this example, we simply print a message when the function is called and when it returns.

When you run this command, `bpftrace` performs two steps:

* First, it compiles the eBPF programs into bytecode and loads them into the kernel.
* Next, it creates the uprobes by passing the binary and function location to the kernel and attaching the loaded eBPF program to the uprobe.

The kernel installs the breakpoint in every process that runs the binary, even in processes started later. The `pg-lock-tracer` tools work the same way, but they use [BCC](https://github.com/iovisor/bcc) and Python instead of `bpftrace`.

## Sections of an ELF File
On Linux, executables and shared libraries use the [Executable and Linkable Format (ELF)](https://en.wikipedia.org/wiki/Executable_and_Linkable_Format). An ELF file is split into sections, each holding a specific type of data. For this blog post, these sections matter most:

* `.text` holds the machine code for functions. The kernel sets a uprobe breakpoint here.
* `.symtab` is the symbol table. It links the names of all functions and global variables, including static ones, to their addresses. The names are kept in `.strtab`.
* `.dynsym` is the dynamic symbol table, and its names are in `.dynstr`. It only lists symbols needed to link the program with shared libraries at runtime, like functions a shared library exports or the program imports.
* `.debug_*` sections store DWARF debug information. This describes the program's source code, including functions, variables, types, and line numbers. DWARF is explained in detail [below](#dwarf-debug-information).

`readelf -S` lists the sections in an ELF file, and `-W` (wide) prints each section on a single line instead of splitting it across two lines. Here is some output from my debug build of PostgreSQL:

```bash
$ readelf -S -W master_DEBUG/bin/postgres
[...]
  [Nr] Name              Type            Address          Off    Size   ES Flg Lk Inf Al
  [ 5] .dynsym           DYNSYM          00000000000157f8 0157f8 046590 18   A  6   1  8
  [ 6] .dynstr           STRTAB          000000000005bd88 05bd88 037a4a 00   A  0   0  1
[...]
  [14] .text             PROGBITS        00000000000ede80 0ede80 8dacee 00  AX  0   0 16
[...]
  [33] .debug_info       PROGBITS        0000000000000000 df4e64 fbd2cb 00      0   0  1
[...]
  [35] .debug_line       PROGBITS        0000000000000000 1e8fb6e 3de218 00      0   0  1
[...]
  [40] .symtab           SYMTAB          0000000000000000 27c9f50 0e2770 18     41 26645  8
  [41] .strtab           STRTAB          0000000000000000 28ac6c0 077142 00      0   0  1
[...]
```

### Stripping
Sections marked with the `A` (alloc) flag are loaded into memory when the program starts. The `.symtab`, `.strtab`, and `.debug_*` sections do not have this flag and have an address of 0, because the program does not need them to run. These sections are only used by tools like debuggers, profilers, and tracers. They can be removed from the binary without affecting the program. This process is called _stripping_.

{% include aligner_custom.html caption="Stripping keeps the sections that are loaded into memory. The symbol table and the debug information are removed from the binary, and distributions ship them in a separate debug package" images="ebpf-dwarf/stripped_binary.svg" link=true %}

### Debug Symbols
When a binary is stripped, the removed sections are kept in a separate debug file. In most distributions, this file is included in a debug package, like `postgresql-17-dbgsym` on Debian.

Each ELF file of a package has its own debug file. The Debian package `postgresql-17` contains 96 ELF files: 17 programs, such as `postgres`, `initdb`, and `pg_ctl`, and 79 shared libraries that the server loads, such as extensions like `pg_stat_statements`, the procedural language `plpgsql`, and the encoding conversions. Therefore, `postgresql-17-dbgsym` contains 96 debug files.

The build ID is used to match a binary with its debug file. The build ID is a unique hash of the binary, stored by the linker in the `.note.gnu.build-id` section. You can see the build ID of the stripped `postgres` binary in the Debian package using `file` or `readelf -n`:

```bash
$ file /usr/lib/postgresql/17/bin/postgres
/usr/lib/postgresql/17/bin/postgres: ELF 64-bit LSB pie executable, x86-64, [...], BuildID[sha1]=f7eaccb57ea91e4f0e07a11e45c65a199f347ace, for GNU/Linux 3.2.0, stripped

$ readelf -n /usr/lib/postgresql/17/bin/postgres
[...]
Displaying notes found in: .note.gnu.build-id
  Owner                Data size 	Description
  GNU                  0x00000014	NT_GNU_BUILD_ID (unique build ID bitstring)
    Build ID: f7eaccb57ea91e4f0e07a11e45c65a199f347ace
[...]
```

After installing the debug package, the debug file is located in `/usr/lib/debug/.build-id/`. It is named after the build ID, with the first two hex digits as a folder name and the rest as the file name, with the suffix `.debug`. The debug file is also an ELF file and includes the removed sections, like the symbol table and the `.debug_*` sections:

```bash
$ file /usr/lib/debug/.build-id/f7/eaccb57ea91e4f0e07a11e45c65a199f347ace.debug
/usr/lib/debug/.build-id/f7/eaccb57ea91e4f0e07a11e45c65a199f347ace.debug: ELF 64-bit LSB shared object, x86-64, [...], BuildID[sha1]=f7eaccb57ea91e4f0e07a11e45c65a199f347ace, for GNU/Linux 3.2.0, with debug_info, not stripped
```

In addition to the build ID, the stripped binary contains a second reference to its debug file, the `.gnu_debuglink` section. It stores the file name of the debug file together with a checksum. `readelf -wk` can be used to print the links of an ELF file to other debug files:

```bash
$ readelf -wk /usr/lib/postgresql/17/bin/postgres
Contents of the .gnu_debuglink section:

  Separate debug info file: eaccb57ea91e4f0e07a11e45c65a199f347ace.debug
  CRC value: 0xb636bc08
```

Both links point to the same file: the file name in `.gnu_debuglink` is the build ID path without the folder `f7/`. Tools look for this file name next to the binary, in its `.debug` subdirectory, and in the corresponding directory below `/usr/lib/debug`.

To keep the following examples short and independent of the package version, they refer to this debug file as `$DEBUG_DEBIAN`:

```bash
$ DEBUG_DEBIAN=/usr/lib/debug/.build-id/f7/eaccb57ea91e4f0e07a11e45c65a199f347ace.debug
```

# Challenges with Production Builds
To install the breakpoint of a uprobe at the function entry, the kernel needs to know the offset of the function in the binary. Tools like `bpftrace` determine this offset from the _symbol table_ or the _dynamic symbol table_ of the binary or shared library and pass it to the kernel when they create the uprobe.

Production builds of PostgreSQL are usually stripped, but more than half of the functions are still visible. That is why the `table_open` example above also works with a production build.

However, some functions are not visible at all, and the compiler changes others so that a uprobe on the function name does not catch them. Two independent properties of a build cause these problems: whether the debug symbols are available, and whether the code is optimized.

| | Without debug symbols (stripped) | With debug symbols (unstripped or debug package installed) |
|---|---|---|
| __Debug build__ (`-O0`) | Uncommon, only functions of the dynamic symbol table can be found by name | All functions can be found by name |
| __Production build__ (`-O2`, maybe [LTO](#link-time-optimization-lto)) | Default of the distributions, only functions of the dynamic symbol table can be found by name | Functions can be found, but the compiler changed many of them |

The following sections explain the problems that arise from stripping and compiler optimizations, and how DWARF debug information can help to solve them.

## Invisible Symbols
Stripping shrinks the size of the binary by removing data that is not needed to run the program:

* It removes the symbol table and the debug information.

* Of the two symbol tables, only the dynamic symbol table is kept, which the dynamic linker needs at runtime. Since extensions need to call functions of the PostgreSQL server, the server is linked with `--export-dynamic`, which includes all non-static functions in the dynamic symbol table.

The following example compares the stripped `postgres` binary of the Debian package with its debug symbols. The `nm` command reads the symbol table, while `nm -D` reads the dynamic symbol table:

```bash
$ nm /usr/lib/postgresql/17/bin/postgres
nm: /usr/lib/postgresql/17/bin/postgres: no symbols

$ nm -D /usr/lib/postgresql/17/bin/postgres | grep -E ' (table_open|exec_simple_query)$'
00000000001f5930 T table_open

$ nm $DEBUG_DEBIAN | grep -E ' (table_open|exec_simple_query)$'
00000000004f6a10 t exec_simple_query
00000000001f5930 T table_open
```

The stripped binary does not have a symbol table, but `table_open` still appears in its dynamic symbol table because it is a non-static function (`T`, a global symbol). `exec_simple_query` is a static function (`t`, a local symbol) and only shows up in the symbol table of the debug symbols.

Stripping affects a large part of PostgreSQL. The symbol table in the debug symbols of the Debian package contains 18,427 functions, and 8,317 of them are static. So, only 10,110 functions are part of the dynamic symbol table of the stripped binary.

> __Impact on uprobes:__ Static functions are not part of the dynamic symbol table, so tools like `bpftrace` cannot find them by name in a stripped production build.

## Inlined Functions
By using _inlining_, the compiler can replace a function call by copying the function's code directly into the calling location. This reduces call overhead and can enable more optimizations. However, inlined copies do not have their own symbols. If you set a uprobe on the function name, it only sets a breakpoint at the symbol's address, which is the out-of-line copy (the standalone function at its symbol, which callers reach with a `call` instruction). As a result, calls to inlined copies are not traced.

### Example: GrantLock
For example, in the PostgreSQL 17 (tag `REL_17_12`) source code, the `GrantLock` function is called in seven places:

```bash
$ git grep -nE '^[[:space:]]+GrantLock\(' -- src/backend
src/backend/storage/lmgr/lock.c:1045:		GrantLock(lock, proclock, lockmode);
src/backend/storage/lmgr/lock.c:2780:				GrantLock(proclock->tag.myLock, proclock, lockmode);
src/backend/storage/lmgr/lock.c:2839:		GrantLock(proclock->tag.myLock, proclock, lockmode);
src/backend/storage/lmgr/lock.c:4333:	GrantLock(lock, proclock, lockmode);
src/backend/storage/lmgr/lock.c:4639:		GrantLock(proclock->tag.myLock, proclock, ExclusiveLock);
src/backend/storage/lmgr/proc.c:1206:					GrantLock(lock, proclock, lockmode);
src/backend/storage/lmgr/proc.c:1776:			GrantLock(lock, proc->waitProcLock, lockmode);
```

In the Debian package, only two of these calls remain. The `objdump -d` command disassembles the binary's machine code, and using `--no-show-raw-insn` leaves out the instruction bytes to make the output shorter:

```bash
$ objdump -d --no-show-raw-insn /usr/lib/postgresql/17/bin/postgres | grep 'call.*<GrantLock@@Base>'
  4ebf8c:   call   4dfb20 <GrantLock@@Base>
  4ec0e0:   call   4dfb20 <GrantLock@@Base>
```

The two remaining calls are in `ProcSleep` and `ProcLockWakeup` in `proc.c`. `GrantLock` is defined in `lock.c`, and without LTO, GCC can only inline a function into callers in the same source file (see [Link Time Optimization](#link-time-optimization-lto)). All five calls in `lock.c` are inlined.

{% include aligner_custom.html caption="A uprobe on the symbol of GrantLock only catches the two remaining calls. The inlined copies have no symbol and are not traced" images="ebpf-dwarf/inlined_problem.svg" link=true %}

### Completely Inlined Functions
Sometimes, a function is inlined everywhere it is used. For example, `FastPathGrantRelationLock` is only called once, by `LockAcquireExtended`, and is inlined at that spot. As a result, the function does not have a symbol in the debug symbols, so the following command produces no output:

```bash
$ nm $DEBUG_DEBIAN | grep FastPathGrantRelationLock
```

> __Impact on uprobes:__ A uprobe on `GrantLock` only catches the two remaining calls, which makes it unreliable for tracing the locking behavior of PostgreSQL. A completely inlined function such as `FastPathGrantRelationLock` cannot be probed by name at all.

## Compiler-Generated Names
GCC also creates specialized copies and split-off parts of functions and names them with a suffix, such as `.part.N` (partial inlining), `.isra.N` (_interprocedural scalar replacement of aggregates_, parameters that are removed or passed differently), `.constprop.N` (a copy for a constant parameter value), and `.cold` (rarely executed code that is moved out of the function).

### Partial Inlining
With partial inlining, only the beginning of a function is inlined into the callers. For example, `CommandCounterIncrement` only does something if the current command ID was used (`if (currentCommandIdUsed)`). GCC moves the rest of the function into `CommandCounterIncrement.part.0`. The following shortened version of the function (without comments and error details) shows which part of the source code ends up where:

```c
void
CommandCounterIncrement(void)
{
	if (currentCommandIdUsed)                  /* CommandCounterIncrement and callers */
	{
		if (IsInParallelMode() || IsParallelWorker())
			ereport(ERROR, ...);               /* CommandCounterIncrement.part.0.cold */

		currentCommandId += 1;                 /* CommandCounterIncrement.part.0 */
		if (currentCommandId == InvalidCommandId)
		{
			currentCommandId -= 1;             /* CommandCounterIncrement.part.0.cold */
			ereport(ERROR, ...);               /* CommandCounterIncrement.part.0.cold */
		}
		currentCommandIdUsed = false;

		SnapshotSetCommandId(currentCommandId);
		AtCCI_LocalCache();
	}
}
```

All lines without a comment are part of `CommandCounterIncrement.part.0`. The symbol table in the debug symbols contains all three parts:

```bash
$ nm $DEBUG_DEBIAN | grep CommandCounterIncrement
0000000000207e50 T CommandCounterIncrement
00000000002062f0 t CommandCounterIncrement.part.0
00000000000eabc4 t CommandCounterIncrement.part.0.cold
```

{% include aligner_custom.html caption="Partial inlining of CommandCounterIncrement: the function is cut into the check at the symbol, the .part.0 copy, and the .cold part with the rarely executed code. Callers with the inlined check call the .part.0 copy directly and bypass the uprobe on the symbol" images="ebpf-dwarf/partial_inlining.svg" link=true %}

> __Impact on uprobes:__ Callers that contain the inlined check call `CommandCounterIncrement.part.0` directly, so a uprobe on `CommandCounterIncrement` misses these calls.

### Cold Parts
`CommandCounterIncrement.part.0.cold` is the cold part of `CommandCounterIncrement.part.0`. It holds the two error paths that raise the errors "cannot start commands during a parallel operation" and "cannot have more than 2^32-2 commands in a transaction". Because these paths are rarely used, GCC puts them in a separate area of the `.text` section to keep the main code compact. The cold part is not a standalone function. It is only reached by jumps from `CommandCounterIncrement.part.0`, so it is not a good target for a uprobe.

### Annotation of Cold Parts
GCC recognizes these paths as rarely used because PostgreSQL marks them accordingly. When `ereport()` is called with a level of `ERROR` or higher, it calls `errstart_cold()`, which is annotated with `__attribute__((cold))`, and ends with `pg_unreachable()` because errors never return.

Separating these paths helps keep the frequently used code compact and improves cache locality. The CPU loads instructions in 64-byte cache lines into a small instruction cache, often 32 KB. If error-handling code sat between the main instructions, these cache lines would include code that almost never runs. The main code would then need more cache lines and memory pages, and the usual case would have to jump over the error handling. The `nm` output above shows this separation: the cold part is at `0xeabc4`, far from `CommandCounterIncrement.part.0` at `0x2062f0`.

### Determining Which Source Code Lines Are in Which Part
To determine which source code lines are in which part, `gdb` can be used. In the following example, the `CommandCounterIncrement.part.0` function is disassembled with the `disassemble /s` command. The `/s` option prints the source code lines along with the instructions.

Each source code line in the output is followed by the instructions that the compiler generated for it. The comments in the shortened function above are taken from this output. To find the source code, `gdb` needs a checkout of PostgreSQL 17.12, e.g., via `-ex 'set substitute-path ./build/.. <path to the checkout>'`. Otherwise, it only prints the line numbers.

```bash
$ gdb -batch -ex "disassemble /s 'CommandCounterIncrement.part.0'" /usr/lib/postgresql/17/bin/postgres
Dump of assembler code for function CommandCounterIncrement:
Address range 0x2062f0 to 0x20634d:
[...]
1113			if (IsInParallelMode() || IsParallelWorker())
   0x0000000000206310 <+32>:	mov    0x7a2762(%rip),%eax        # 0x9a8a78 <ParallelWorkerNumber>
   0x0000000000206316 <+38>:	test   %eax,%eax
   0x0000000000206318 <+40>:	jns    0xeabc4 <CommandCounterIncrement.part.0.cold>
[...]
1118			currentCommandId += 1;
   0x000000000020631e <+46>:	mov    0x7bb140(%rip),%eax        # 0x9c1464 <currentCommandId>
   0x0000000000206324 <+52>:	lea    0x1(%rax),%edi
   0x0000000000206327 <+55>:	mov    %edi,0x7bb137(%rip)        # 0x9c1464 <currentCommandId>

1119			if (currentCommandId == InvalidCommandId)
   0x000000000020632d <+61>:	cmp    $0xffffffff,%edi
   0x0000000000206330 <+64>:	je     0xeac00 <CommandCounterIncrement-1160944>
[...]
Address range 0xeabc4 to 0xeac46:
./build/../src/backend/access/transam/xact.c:
1114				ereport(ERROR,
   0x00000000000eabc4 <-1161004>:	xor    %esi,%esi
[...]
1121				currentCommandId -= 1;
   0x00000000000eac00 <-1160944>:	xor    %esi,%esi
   0x00000000000eac02 <-1160942>:	mov    $0x15,%edi
   0x00000000000eac07 <-1160937>:	movl   $0xfffffffe,0x8d6853(%rip)        # 0x9c1464 <currentCommandId>

1122				ereport(ERROR,
   0x00000000000eac11 <-1160927>:	call   0x163c79 <errstart_cold>
[...]
End of assembler dump.
```

The output shows two address ranges. The first starts at `0x2062f0`, which is the address of `CommandCounterIncrement.part.0` in the `nm` output above. The second starts at `0xeabc4`, which is the address of the cold part. Since GCC created the cold part by moving rarely used code out of `.part.0`, the debug information still treats both as one function, and `gdb` lists them together under the name `CommandCounterIncrement`. Because the cold part comes before `.part.0` in memory, its instructions have negative offsets (for example, `<-1161004>`). For the same reason, `gdb` shows the jump target in the cold part as `<CommandCounterIncrement-1160944>`.

The first range handles the function's main work. The parallel mode check at line 1113 jumps to the cold part (`jns 0xeabc4`) if the backend is a parallel worker. The increment at line 1118 and the overflow check at line 1119 also run here. The code only jumps to the cold part (`je 0xeac00`) if there is an overflow. The second range holds the rarely used code: the `ereport` at line 1114, the `currentCommandId -= 1` at line 1121, and the `ereport` at line 1122. The `xor` and `mov` instructions listed under line 1121 already prepare the arguments of the following `ereport` call, since the compiler mixes the instructions of neighboring source lines. The check `if (currentCommandIdUsed)` at line 1106 does not have any instructions in either range, because it is part of `CommandCounterIncrement` itself and also appears in callers that inline it.

## Link Time Optimization (LTO)
Without LTO, the compiler only optimizes each source file on its own. With LTO, the compiler optimizes the entire program again when it is linked. This allows functions to be inlined across different source files.

> <i class="fa-solid fa-circle-info" aria-hidden="true"></i> __Motivation:__ Inlining across source files is the main motivation for LTO. Without it, a call to a function from another source file, like the calls of `GrantLock` in `proc.c` (see [Example: GrantLock](#example-grantlock)), always remains a call, even if the function is small. With LTO, the compiler can inline such functions and optimize the code around them, which makes the program faster.

Ubuntu turns on LTO by default for its packages on amd64, arm64, ppc64el, and s390x (unless a package is on the [LTO disabled list](https://launchpad.net/ubuntu/+source/lto-disabled-list)). The [PGDG packages](https://wiki.postgresql.org/wiki/Apt) for Ubuntu are built with LTO as well, because they follow the default build flags of the distribution. Debian, however, does not enable LTO by default. On Debian-based systems, you can check if LTO is enabled by default with `dpkg-buildflags`.

```bash
# Debian 13
$ dpkg-buildflags --query-features optimize
Feature: lto
Enabled: no

# Ubuntu 24.04
$ dpkg-buildflags --query-features optimize
Feature: lto
Enabled: yes
```

The command `dpkg-buildflags` only shows the defaults of the distribution. The actual flags that were used to build PostgreSQL are shown by `pg_config --cflags` (the same information is available in SQL via `SELECT setting FROM pg_config WHERE name = 'CFLAGS'`). The Debian package does not use LTO, while the Ubuntu package is built with `-flto=auto`:

```bash
# Debian 13
$ /usr/lib/postgresql/17/bin/pg_config --cflags
[...] -g -g -O2 -Werror=implicit-function-declaration -fstack-protector-strong -fstack-clash-protection -Wformat -Werror=format-security -fcf-protection -fno-omit-frame-pointer

# PGDG for Ubuntu 24.04
$ /usr/lib/postgresql/17/bin/pg_config --cflags
[...] -g -g -O2 -fno-omit-frame-pointer -mno-omit-leaf-frame-pointer -flto=auto -ffat-lto-objects -fstack-protector-strong -fstack-clash-protection -Wformat -Werror=format-security -fcf-protection -fno-omit-frame-pointer
```

### Cross-File Inlining
Without LTO, GCC can only inline a function into the callers in the same source file. With LTO, it can see the whole program and inline functions into callers in other source files, which removes many more direct calls.

The table below shows how many direct calls there are in the `postgresql-17` package for Debian 13 without LTO and for PGDG on Ubuntu 24.04 with LTO. The counts were measured with `objdump -d` and `grep -E '(call|jmp) .*<table_close@@Base>'`, so they include tail calls (a `jmp` instead of a `call` at the end of a function). For example, 640 of the 708 calls of `table_close` in the Debian package are `call` instructions and 68 are tail calls.

| Function | Debian (without LTO) | Ubuntu (with LTO) |
|---|---|---|
| `table_close` | 708 | 0 |
| `GrantLock` | 2 | 0 |

When LTO is used, `table_close` (from `table.c`) gets inlined into all its callers in other PostgreSQL source files (as copies of `sequence_close`, see [Merged Functions](#merged-functions)). In the Ubuntu package, no code calls `table_close` or `GrantLock` directly. Only extensions that use the dynamic symbol table still call the out-of-line version of these functions.

### Renamed Static Functions
LTO also changes the names of static functions. At link time, GCC does a full analysis of the whole program in a single step and decides, for example, which functions to inline where. It then splits the program up into partitions (128 by default) and compiles each partition into machine code as if it were a separate object file.

Each partition is compiled separately, so a function in one partition can only call a function in another partition via a symbol (just as with a call between two object files). A static function used in another partition gets the suffix `.lto_priv.N`, so its name is unique across the entire program. The symbol table in the debug symbols of the Ubuntu package lists 6,044 of these functions (e.g., `exec_simple_query`). The following example compares the debug symbols from the Debian package (`$DEBUG_DEBIAN`) with those from the Ubuntu package (`$DEBUG_UBUNTU`):

```bash
$ DEBUG_UBUNTU=/usr/lib/debug/.build-id/14/a23191a7e3183886425025f7e2bd27b4a304f3.debug

$ nm $DEBUG_DEBIAN | grep ' exec_simple_query'
00000000004f6a10 t exec_simple_query
00000000001448db t exec_simple_query.cold

$ nm $DEBUG_UBUNTU | grep ' exec_simple_query'
00000000005690a0 t exec_simple_query.lto_priv.0
00000000001438ac t exec_simple_query.lto_priv.0.cold
```

> __Impact on uprobes:__ In the Ubuntu package, uprobes on `table_close` and `GrantLock` are not triggered by PostgreSQL itself, since all calls are inlined. Static functions such as `exec_simple_query` are renamed, so a uprobe on their name does not find them, even with the debug symbols.

## Merged Functions
Since PostgreSQL 17, `table_close` and `sequence_close` have the same code. Both just call `relation_close`:

```c
void
table_close(Relation relation, LOCKMODE lockmode)
{
	relation_close(relation, lockmode);
}

void
sequence_close(Relation relation, LOCKMODE lockmode)
{
	relation_close(relation, lockmode);
}
```

GCC merges functions with identical code using identical code folding (`-fipa-icf`), which is enabled by `-O2`. Without LTO, GCC can only merge functions within one source file, and `table_close` (`table.c`) and `sequence_close` (`sequence.c`) are defined in different files. When using LTO, calls to `table_close` are replaced with inlined copies of `sequence_close`. In the debug information of the Ubuntu package, `table_close` has no copies, while `sequence_close` has 705 inlined copies, even though the source code only calls `sequence_close` a few times. In the Debian package, both functions have one out-of-line copy each and no inlined copies.

> __Impact on uprobes:__ In the Ubuntu package, tracing `table_close` actually traces the copies of `sequence_close`, so you cannot tell the difference between closing a sequence and closing a table.

## Capturing Function Parameters
Tracing a function call alone is often not enough; the function parameters are also needed. For example, `pg-lock-tracer` reads the lock and lock mode from the parameters of `GrantLock(LOCK *lock, PROCLOCK *proclock, LOCKMODE lockmode)`, to report which lock was granted and in which mode.

When the out-of-line copy runs, the parameters follow the calling convention. On x86_64, the first parameter is in `%rdi`, the second in `%rsi`, and the third in `%rdx`. An eBPF program can read them using `PT_REGS_PARM1(ctx)`, `PT_REGS_PARM2(ctx)`, and `PT_REGS_PARM3(ctx)`.

Inlined copies do not use the calling convention. The compiler leaves the values wherever they happen to be in the caller. The debug information from the Debian package shows that the parameters of `GrantLock` are stored in the following locations:

| Copy of `GrantLock` | `lock` | `lockmode` |
|---|---|---|
| Out-of-line copy (symbol) | `%rdi` | `%rdx` |
| Inlined in `LockAcquireExtended` | `%r10` | `%r13` |
| Inlined in `LockAcquireExtended` (via `FastPathTransferRelationLocks`) | `%r8` | `%r12` |
| Inlined in `AtPrepare_Locks` (via `FastPathGetRelationLockEntry`) | `%rax` | `%rdx` |
| Inlined in `lock_twophase_recover` | `%r9` | `%r14` |
| Inlined in `VirtualXactLock` | `%rdx` | constant `7` (`ExclusiveLock`) |

The same is true for the `.isra.N` and `.constprop.N` copies. Their parameters are also stored differently than in the source code.

> __Impact on uprobes:__ Each copy of a function stores its parameters in different places. If you read them using the calling convention, you get the wrong values for inlined and specialized copies. Only the debug information tells you where the parameters are in each copy.

## Missing Frame Pointers
`pg-lock-tracer` lets you print the stack trace of a uprobe or uretprobe, which helps you see which code called the function (e.g., you can determine which function requested a lock).

The kernel creates this stack trace by following the chain of frame pointers. On x86_64, the register `%rbp` (the frame pointer) points to the stack frame of the current function. At this address, the function has saved the frame pointer of its caller, which in turn points to the stack frame of the caller, and so on. So, the stack frames form a linked list. Next to each saved frame pointer, the stack contains the return address into the caller, which the `call` instruction of the caller pushes onto the stack. The kernel starts at the current `%rbp`, follows the saved frame pointers from frame to frame, and collects the return addresses along the way.

### Why Frame Pointers Are Omitted
A function can run without a frame pointer, so compilers often leave it out in optimized builds. On x86_64, GCC turns on `-fomit-frame-pointer` by default at `-Og`, `-O1`, and higher, which allows `%rbp` to be used as a general-purpose register. Keeping frame pointers reduces performance slightly because the compiler has one less register to use, and each function runs a few extra instructions to keep the chain. When Ubuntu enabled frame pointers by default in version 24.04, Canonical estimated the performance impact was about 1–2% in most cases on 64-bit systems ([Ubuntu performance engineering with frame pointers by default](https://ubuntu.com/blog/ubuntu-performance-engineering-with-frame-pointers-by-default)).

Without frame pointers, the kernel cannot walk the stack, and stack traces may end early or show incorrect addresses.

{% include aligner_custom.html caption="Left: the saved frame pointers link the stack frames, and the return addresses next to them form the stack trace. Right: LockRelationOid omits its frame pointer and uses %rbp as a general-purpose register. The frame pointer saved by LockAcquireExtended then contains an arbitrary value, and the frames above can no longer be reached" images="ebpf-dwarf/frame_pointers.svg" link=true %}

### Checking for Frame Pointers
To find out if a function keeps its frame pointer, look at its first instructions. On x86_64, the function saves `%rbp` to the stack and sets it to the stack pointer using `push %rbp` and `mov %rsp,%rbp`. If control-flow protection is enabled, like in the Debian package, you will see an `endbr64` instruction at the start.

> <i class="fa-solid fa-circle-info" aria-hidden="true"></i> __Background:__ The `endbr64` instruction ("End Branch 64-bit") is part of the indirect branch tracking of Intel's Control-flow Enforcement Technology (CET). With indirect branch tracking enabled, an indirect call or jump must land on an `endbr64` instruction; otherwise, the CPU raises an exception. GCC adds it with `-fcf-protection`, which is part of the default build flags of Debian. On CPUs without CET, it does nothing: "_The ENDBR32 and ENDBR64 instructions will have the same effect as the NOP instruction on Intel 64 processors that do not support CET._" (Section "Indirect Branch Tracking", Volume 1 of the [Intel 64 and IA-32 Architectures Software Developer's Manual](https://www.intel.com/content/www/us/en/content-details/782158/intel-64-and-ia-32-architectures-software-developer-s-manual-combined-volumes-1-2a-2b-2c-2d-3a-3b-3c-3d-and-4.html)). On current Linux distributions, the instruction is a `nop` even on CPUs with CET, since the Linux kernel does not enable indirect branch tracking for user-space programs (a [patch series](https://lkml.iu.edu/2606.0/11649.html) to add it has not been merged).

The start address is the address of `table_open` from the `nm -D` output above, and the stop address limits the output to the first instructions:

```bash
$ objdump -d --no-show-raw-insn --start-address=0x1f5930 --stop-address=0x1f5938 /usr/lib/postgresql/17/bin/postgres
[...]
00000000001f5930 <table_open@@Base>:
  1f5930:	endbr64
  1f5934:	push   %rbp
  1f5935:	mov    %rsp,%rbp
```

On arm64, the function instead stores the frame pointer and the return address on the stack (`stp x29, x30, [sp, ...]`) and then sets the frame pointer (`mov x29, sp` or `add x29, sp, ...`).

Whether the PostgreSQL binary has frame pointers depends on the distribution and the architecture. The Debian and Ubuntu PostgreSQL packaging ([`server/postgresql.mk`](https://salsa.debian.org/postgresql/postgresql-common/-/blob/master/server/postgresql.mk) in `postgresql-common`) includes `-fno-omit-frame-pointer` for amd64 (and likewise for the PGDG packages), so the Debian 13 package that we are using in this blog post keeps its frame pointers. On arm64, GCC keeps the frame pointer by default. Ubuntu also adds `-mno-omit-leaf-frame-pointer`, which keeps the frame pointer in leaf functions as well.

A leaf function is a function that does not call any other function, such as `GrantLock`. Since no other function is called, the compiler can omit its frame pointer even with `-fno-omit-frame-pointer`. However, if a stack trace is taken inside such a function, `%rbp` still points to the stack frame of the caller, and the caller itself is missing from the stack trace.

> __Impact on uprobes:__ The uprobe works even if there are no frame pointers. However, the stack traces that the eBPF program collects may stop too soon or show incorrect addresses. Adding debug symbols does not fix this because the kernel does not use them for stack unwinding.

# Tracing Production Builds with DWARF
Now that we have discussed the problems that arise when tracing production builds of PostgreSQL, it is clear why `pg-lock-tracer` could not be used with them until now. The tool uses the DWARF debug information to overcome most of the problems described above.

[DWARF](https://dwarfstd.org/) is a standardized format for debug information. It was designed for debuggers like `gdb`, which use it to map machine code back to functions, source code lines, and variables. The compiler generates it when a program is built with `-g`, and stores it in the `.debug_*` sections of the ELF file. The following table shows which DWARF information solves each problem and where it is described:

| Challenge | DWARF information used | Described in |
|---|---|---|
| [Invisible Symbols](#invisible-symbols) | `DW_TAG_subprogram` with `DW_AT_low_pc` | [Finding All Copies](#finding-all-copies-of-a-function) |
| [Inlined Functions](#inlined-functions) | `DW_TAG_inlined_subroutine` with `DW_AT_abstract_origin` and `DW_AT_entry_pc` | [Finding All Copies](#finding-all-copies-of-a-function) |
| [Compiler-Generated Names](#compiler-generated-names) | `DW_AT_abstract_origin` of the `.isra.N` and `.constprop.N` copies, the inlined check instead of the `.part.N` copies, `DW_AT_ranges` for `.cold` parts | [Finding All Copies](#finding-all-copies-of-a-function) |
| [Link Time Optimization](#link-time-optimization-lto) | `<artificial>` compile units, `DW_AT_name` without `.lto_priv.N` | [Compile Units with LTO](#compile-units-with-lto), [Finding All Copies](#finding-all-copies-of-a-function) |
| [Merged Functions](#merged-functions) | No copies of `table_close`, fallback to `sequence_close` | [Probing Merged Functions](#probing-merged-functions) (partly solved) |
| [Capturing Function Parameters](#capturing-function-parameters) | `DW_AT_location` of `DW_TAG_formal_parameter` | [Reading Function Parameters](#reading-function-parameters) |
| [Missing Frame Pointers](#missing-frame-pointers) | Not solved, the kernel does not use DWARF for unwinding | [Limitations](#limitations) |

## DWARF Debug Information
This section describes how the debug information is laid out: the sections in which it is stored, the entries that describe the functions and their parameters, and the way inlined copies and LTO appear in it.

### DWARF Sections
The debug file of the Debian package contains the following sections:

```bash
$ readelf -S -W $DEBUG_DEBIAN
[...]
  [Nr] Name              Type            Address          Off    Size   ES Flg Lk Inf Al
  [31] .debug_aranges    PROGBITS        0000000000000000 2e1b58 003473 00   C  0   0  8
  [32] .debug_info       PROGBITS        0000000000000000 2e4fd0 74caf4 00   C  0   0  8
  [33] .debug_abbrev     PROGBITS        0000000000000000 a31ac8 033895 00   C  0   0  8
  [34] .debug_line       PROGBITS        0000000000000000 a65360 255a5f 00   C  0   0  8
  [35] .debug_str        PROGBITS        0000000000000000 cbadc0 0480be 01 MSC  0   0  8
  [36] .debug_line_str   PROGBITS        0000000000000000 d02e80 002603 01 MSC  0   0  8
  [37] .debug_loclists   PROGBITS        0000000000000000 d05488 2c13ba 00   C  0   0  8
  [38] .debug_rnglists   PROGBITS        0000000000000000 fc6848 06df4f 00   C  0   0  8
[...]
```

* `.debug_info` describes the program as a tree of entries.
* `.debug_abbrev` defines the layout of these entries, which keeps `.debug_info` compact.
* `.debug_str` and `.debug_line_str` hold strings, like the names of functions and source files.
* `.debug_line` connects machine code addresses to source code lines. `gdb` used this mapping to determine which source code lines are in which part of a function (see [above](#determining-which-source-code-lines-are-in-which-part)).
* `.debug_loclists` stores the locations of variables and parameters that change within a function.
* `.debug_rnglists` stores address ranges, for example, of code that is split into several parts.
* `.debug_aranges` maps addresses to compile units, so a tool can quickly find the compile unit of an address.

### Debugging Information Entries
The section `.debug_info` contains a tree of _Debugging Information Entries_ (DIEs). Each DIE has a tag that indicates what it describes, along with a list of attributes for more detail. For example, a function is represented by a DIE with the tag `DW_TAG_subprogram` and attributes like `DW_AT_name` (the function's name), `DW_AT_low_pc`, and `DW_AT_high_pc` (the address range of its machine code). The root of each tree is a compile unit (`DW_TAG_compile_unit`), which usually matches one source file. Its children describe the file's functions, types, and global variables. A function's children describe its parameters (`DW_TAG_formal_parameter`), local variables (`DW_TAG_variable`), and any inlined functions (`DW_TAG_inlined_subroutine`).

### Compile Units
The tool `llvm-dwarfdump` can be used to print the DIEs. `--show-children` also prints the children of a DIE, and `--show-parents` the DIEs that contain it. The debug file of `postgres` contains 836 compile units, one for each `.c` file that is linked into the binary. Without LTO, each object file (`.o`) contains exactly one compile unit, and the linker puts the compile units of all object files one after another into `.debug_info`. The following command prints the compile unit of `lock.c` and its direct children (`--recurse-depth=1`):

```bash
$ llvm-dwarfdump --debug-info=0x0099fe26 --show-children --recurse-depth=1 $DEBUG_DEBIAN
[...]
0x0099fe26: DW_TAG_compile_unit
              DW_AT_producer	("GNU C17 14.2.0 -mtune=generic -march=x86-64 -g -g -O2 [...]")
              DW_AT_language	(DW_LANG_C11)
              DW_AT_name	("./build/../src/backend/storage/lmgr/lock.c")
              DW_AT_comp_dir	("./build/src/backend/storage/lmgr")
              DW_AT_ranges	(0x0009cde1
                 [0x00000000004de800, 0x00000000004e2e16)
                 [0x0000000000141f8c, 0x0000000000142967))
[...]
0x009a0382:   DW_TAG_structure_type
                DW_AT_name	("LOCALLOCK")
                DW_AT_decl_file	("./build/src/backend/storage/lmgr/./build/../src/include/storage/lock.h")
                DW_AT_decl_line	(426)
[...]
0x009a0759:   DW_TAG_variable
                DW_AT_name	("LockConflicts")
                DW_AT_decl_file	("./build/src/backend/storage/lmgr/./build/../src/backend/storage/lmgr/lock.c")
                DW_AT_decl_line	(64)
                DW_AT_location	(DW_OP_addr 0x83ad00)
[...]
0x009a0932:   DW_TAG_subprogram
                DW_AT_name	("ProcNumberGetProc")
                DW_AT_decl_file	("./build/src/backend/storage/lmgr/./build/../src/include/storage/procarray.h")
                DW_AT_decl_line	(67)
                DW_AT_declaration	(true)
[...]
```

The compile unit itself describes where the code comes from:

* `DW_AT_name` is the source file, not the object file. Debian builds PostgreSQL in a separate `build/` directory, so the compiler sees the path `build/../src/backend/storage/lmgr/lock.c`.
* `DW_AT_comp_dir` is the directory in which the compiler ran.
* `DW_AT_producer` records the compiler and its flags.
* `DW_AT_ranges` lists the machine code of the file. The first range holds the functions of `lock.c`, the second one their cold parts (e.g., `SetupLockInTable.cold`).

Its children describe not only `lock.c` itself, but also everything that `lock.c` uses from the included header files:

* `LockConflicts` is a static variable defined in line 64 of `lock.c`. `DW_AT_location` contains its address.
* `LOCALLOCK` is a structure defined in the header file `lock.h`.
* `ProcNumberGetProc` is a function from `procarray.h` that `lock.c` calls. `DW_AT_declaration` marks it as a declaration; its code is described in the compile unit of `procarray.c`.

### Abstract Instances and Copies
`--name` selects the DIEs of a function. The output contains three kinds of DIEs for `GrantLock` from the compile unit of `lock.c`. The first one is the abstract instance:

```bash
$ llvm-dwarfdump --name=GrantLock --show-children --show-parents $DEBUG_DEBIAN
[...]
0x0099fe26: DW_TAG_compile_unit
              DW_AT_name	("./build/../src/backend/storage/lmgr/lock.c")

0x009a586a:   DW_TAG_subprogram
                DW_AT_name	("GrantLock")
                DW_AT_decl_line	(1558)
                DW_AT_inline	(DW_INL_inlined)

0x009a5873:     DW_TAG_formal_parameter
                  DW_AT_name	("lock")
                  DW_AT_type	(0x0000000000119d58 "LOCK *")

0x009a588b:     DW_TAG_formal_parameter
                  DW_AT_name	("lockmode")
                  DW_AT_type	(0x0000000000117fd6 "LOCKMODE")
```

The abstract instance (`0x009a586a`) describes the function as written in the source code: its name, the line of its declaration in `lock.c`, and its parameters with their names and types. `DW_AT_inline` shows that the function was inlined. This DIE has no address, since it does not describe any machine code.

The second DIE is the out-of-line copy:

```bash
[...]
0x009a7732:   DW_TAG_subprogram
                DW_AT_abstract_origin	(0x009a586a "GrantLock")
                DW_AT_low_pc	(0x00000000004dfb20)
                DW_AT_high_pc	(0x00000000004dfb5b)

0x009a7742:     DW_TAG_formal_parameter
                  DW_AT_abstract_origin	(0x009a5873 "lock")
                  DW_AT_location	(DW_OP_reg5 RDI)

0x009a774c:     DW_TAG_formal_parameter
                  DW_AT_abstract_origin	(0x009a588b "lockmode")
                  DW_AT_location	(0x0048a227:
                     [0x00000000004dfb20, 0x00000000004dfb32): DW_OP_reg1 RDX
                     [0x00000000004dfb32, 0x00000000004dfb38): DW_OP_reg0 RAX
                     [0x00000000004dfb38, 0x00000000004dfb5b): DW_OP_reg2 RCX)
```

The out-of-line copy (`0x009a7732`) is a `DW_TAG_subprogram` without a name. Instead, `DW_AT_abstract_origin` refers to the abstract instance. `DW_AT_low_pc` is the address of the copy, which is also the address of the `GrantLock` symbol (`nm $DEBUG_DEBIAN` prints `00000000004dfb20 T GrantLock`). Its parameters refer to the parameters of the abstract instance, but have their own `DW_AT_location`. `lock` is in `%rdi` as set by the calling convention. Some locations change within a copy. For example, `lockmode` moves from `%rdx` to `%rax` and then to `%rcx`. These location lists are stored in `.debug_loclists`.

The third DIE is an inlined copy:

```bash
[...]
0x009a169b:   DW_TAG_subprogram
                DW_AT_name	("lock_twophase_recover")

0x009a1ee4:     DW_TAG_inlined_subroutine
                  DW_AT_abstract_origin	(0x009a586a "GrantLock")
                  DW_AT_entry_pc	(0x00000000004e2311)
                  DW_AT_ranges	(0x0009cc51
                     [0x00000000004e2311, 0x00000000004e233f)
                     [0x00000000004e2378, 0x00000000004e2383))
                  DW_AT_call_line	(4333)

0x009a1efa:       DW_TAG_formal_parameter
                    DW_AT_abstract_origin	(0x009a5873 "lock")
                    DW_AT_location	(0x00485dc2:
                       [0x00000000004e2311, 0x00000000004e233f): DW_OP_reg9 R9
                       [0x00000000004e2372, 0x00000000004e2383): DW_OP_reg9 R9)

0x009a1f10:       DW_TAG_formal_parameter
                    DW_AT_abstract_origin	(0x009a588b "lockmode")
                    DW_AT_location	(0x00485df2:
                       [0x00000000004e2311, 0x00000000004e233f): DW_OP_reg14 R14
                       [0x00000000004e2372, 0x00000000004e2383): DW_OP_reg14 R14)
[...]
```

The inlined copy (`0x009a1ee4`) is a child of `lock_twophase_recover`, which calls `GrantLock` in line 4333 of `lock.c` (`DW_AT_call_line`). It also refers to the abstract instance using `DW_AT_abstract_origin`. Its machine code consists of two address ranges (`DW_AT_ranges`), and `DW_AT_entry_pc` is the address of its first instruction. Its parameters have their own locations as well: `lock` is in `%r9` and `lockmode` is in `%r14`. These locations are shown in the table in [Capturing Function Parameters](#capturing-function-parameters).

{% include aligner_custom.html caption="The DIEs of GrantLock in the compile unit of lock.c. Both copies refer to the abstract instance with DW_AT_abstract_origin and have their own parameter locations" images="ebpf-dwarf/die_tree.svg" link=true %}

So, the `DW_AT_abstract_origin` connects every copy of a function to its abstract instance. With LTO, the abstract instance might be in a different compile unit than its copies. With `dwz`, it could even be in another file (see [Partial Units and Supplementary Files](#partial-units-and-supplementary-files)).

### Compile Units with LTO
With LTO, a compile unit does not correspond to an object file anymore. The debug file for the Ubuntu package (`$DEBUG_UBUNTU`) includes the same 836 compile units from the `.c` files, along with 128 compile units called `<artificial>`.

{% include aligner_custom.html caption="Without LTO, each object file contributes one compile unit with its code. With LTO, the compile units of the source files only describe the source code, and the code and the copies of the functions are in &lt;artificial&gt; compile units" images="ebpf-dwarf/compile_units.svg" link=true %}

When GCC compiles a source file, it creates a compile unit that describes the source code, including types, declarations, and abstract instances of functions. This compile unit does not have an address range because the machine code is only produced during linking:

```bash
$ llvm-dwarfdump --debug-info=0x00ee3829 $DEBUG_UBUNTU
[...]
0x00ee3829: DW_TAG_compile_unit
              DW_AT_language	(DW_LANG_C11)
              DW_AT_name	("/usr/src/postgresql-17-17.12-1.pgdg24.04+1/build/../src/backend/storage/lmgr/lock.c")
              DW_AT_comp_dir	("/usr/src/postgresql-17-17.12-1.pgdg24.04+1/build/src/backend/storage/lmgr")
              DW_AT_stmt_list	(0x007a6528)
```

At link time, GCC splits the whole program into partitions (the partitions from [Renamed Static Functions](#renamed-static-functions), 128 by default) and compiles each of them into an `<artificial>` compile unit. These compile units contain the machine code, and with it the copies of functions from many source files. `DW_AT_producer` shows that such a compile unit was generated at link time (`-fltrans`) from GCC's intermediate representation (`GNU GIMPLE`). The out-of-line copy of `GrantLock` is part of such a compile unit:

```bash
$ llvm-dwarfdump --debug-info=0x0086c4b9 --show-parents $DEBUG_UBUNTU
[...]
0x0086b65f: DW_TAG_compile_unit
              DW_AT_producer	("GNU GIMPLE 13.3.0 [...] -ffat-lto-objects -fltrans")
              DW_AT_language	(DW_LANG_C11)
              DW_AT_name	("<artificial>")
              DW_AT_comp_dir	("/usr/src/postgresql-17-17.12-1.pgdg24.04+1/build/src/backend")
              DW_AT_ranges	(0x0010a001
                 [0x00000000005504c0, 0x000000000055f282)
                 [0x00000000001413cd, 0x0000000000142744))

0x0086c4b9:   DW_TAG_subprogram
                DW_AT_abstract_origin	(0x0000000000ee51b5 "GrantLock")
                DW_AT_low_pc	(0x0000000000550f80)
                DW_AT_high_pc	(0x0000000000550fbb)
```

`DW_AT_abstract_origin` points from the `<artificial>` compile unit to the abstract instance of `GrantLock` (`0x00ee51b5`) in the compile unit of `lock.c`. All copies of `GrantLock` in the Ubuntu package (one out-of-line copy and seven inlined copies) are part of `<artificial>` compile units. So, a tool that only searches the compile unit of `lock.c` does not find any of them.

### Partial Units and Supplementary Files
Debug information is large, and much of the data is duplicated. For example, the same header files are included in many source files, leading to the same types being described in many compile units. To reduce the size of debug files, Debian and Ubuntu process them with `dwz` after the build.

`dwz` moves duplicated DIEs into partial units (`DW_TAG_partial_unit`), which compile units include using `DW_TAG_imported_unit`. The Debian debug file of `postgres` contains 836 compile units and 6,706 partial units. The compile unit of `lock.c` imports 22 of them, for example, the partial unit `0x119be4` (the `DW_TAG_imported_unit` at `0x0099fe58` refers to it with `DW_AT_import`). The type `LOCK *` of the parameter `lock` in the output above (`0x119d58`) is part of this partial unit:

```bash
$ llvm-dwarfdump --debug-info=0x119d58 --show-parents $DEBUG_DEBIAN
[...]
0x00119be4: DW_TAG_partial_unit
              DW_AT_stmt_list	(0x003a327b)
              DW_AT_comp_dir	("./build/src/backend/storage/lmgr")

0x00119d58:   DW_TAG_pointer_type
                DW_AT_byte_size	(8)
                DW_AT_type	(0x00119d4d "LOCK")
```

`dwz` can also move DIEs and strings that are used by several binaries of a package into a supplementary file. A debug file refers to it in the `.gnu_debugaltlink` section, which contains the path and the build ID of the supplementary file. The debug file of `postgres` in the Ubuntu package uses such a file:

```bash
$ readelf -wk $DEBUG_UBUNTU
Contents of the .gnu_debugaltlink section:

  Separate debug info file: /usr/lib/debug/.dwz/x86_64-linux-gnu/postgresql-17.debug
  Build-ID (0x14 bytes):
 4e c0 e0 5e 4f fb 3e 28 57 5a f6 fb 8a 79 96 9d 1d 08 fa d4
```

In the Debian package, 95 of the 96 debug files (see [Debug Symbols](#debug-symbols)) refer to the same supplementary file; only the debug file of `postgres` does not. `dwz` only uses the supplementary file for a debug file if this makes the debug file smaller. For `postgres`, the debug information would have grown from 15.8 MB to 16.2 MB, so `dwz` kept the version without references to the supplementary file (the [build log](https://buildd.debian.org/status/fetch.php?pkg=postgresql-17&arch=amd64&ver=17.9-0%2Bdeb13u1&stamp=1772230782&raw=0) of version 17.9 reports "DWARF compression not beneficial"). DIEs refer to the supplementary file with the forms `DW_FORM_GNU_ref_alt` (a DIE) and `DW_FORM_GNU_strp_alt` (a string). The `-v` option of `llvm-dwarfdump` shows the form of each attribute. In the Ubuntu package, even the name of the parameter `lock` of `GrantLock` is stored in the supplementary file:

```bash
$ llvm-dwarfdump -v --debug-info=0x00ee51be $DEBUG_UBUNTU
[...]
0x00ee51be: DW_TAG_formal_parameter [5]   (0x00ee51b5)
              DW_AT_name [DW_FORM_GNU_strp_alt]	(alt indirect string, offset: 0x172aa)
              DW_AT_type [DW_FORM_GNU_ref_alt]	(<alt 0x26f3b>)
```

`llvm-dwarfdump` does not follow these references and prints only the offsets in the supplementary file. The string at offset `0x172aa` is `lock`, and the DIE at `0x26f3b` is the type `LOCK *`. A tool that reads the debug information has to load the supplementary file as well; otherwise, the names and types of such DIEs are missing. `pg-lock-tracer` loads the file referenced by `.gnu_debugaltlink` and does not use debug information whose supplementary file is missing.

## Finding All Copies of a Function
`pg-lock-tracer` needs the address of every copy for each traced function. It looks through the debug information for all DIEs tagged as `DW_TAG_subprogram` or `DW_TAG_inlined_subroutine` with the function's name. Since copies do not have a `DW_AT_name`, `pg-lock-tracer` uses `DW_AT_abstract_origin` to find the abstract instance and gets the name from there. It skips DIEs without machine code, like the abstract instance itself or the declaration of `GrantLock` in the `proc.c` compile unit (`DW_AT_declaration`).

Because copies do not have symbols, `pg-lock-tracer` attaches uprobes by address. The kernel only needs the instruction's offset in the binary (see [Challenges with Production Builds](#challenges-with-production-builds)), and BCC's `attach_uprobe()` can use an address instead of a symbol name. The out-of-line copy at a function's symbol is still probed using the symbol and reads its parameters based on the calling convention. All other copies are probed by their address. This approach also fixes the [invisible symbols](#invisible-symbols) issue: for example, a static function like `exec_simple_query` has no symbol in a stripped binary, so its out-of-line copy is probed at the address from the debug information. For `GrantLock` in the Debian package, this means one probe on the symbol and five probes at the inlined copies:

{% include aligner_custom.html caption="GrantLock is probed on its symbol and at each inlined copy. Every probe reads the parameters from its own locations and calls the same handler" images="ebpf-dwarf/inlined_copies.svg" link=true %}

### Searching the Right Compile Units
Function names are not unique in a program. Static functions in different source files can have the same name. For example, the debug file of `postgres` contains two static functions named `writetup_heap`, one in `tuplesortvariants.c` and one in `tuplestore.c`. Therefore, each probe of `pg-lock-tracer` also names the source file of the function (e.g., `lock.c` for `GrantLock`), and `pg-lock-tracer` only searches the compile units of this file. This also makes the search faster, since only a small part of the DIEs has to be read.

With LTO, copies are included in `<artificial>` compile units (see [Compile Units with LTO](#compile-units-with-lto)). `pg-lock-tracer` also looks at `<artificial>` compile units where the line program (the line table in `.debug_line`) lists the source file. The file list is kept in the line program header and can be checked without reading the DIEs. In these compile units, copies are ignored if their abstract instance belongs to another source file's compile unit. Renamed static functions do not need special handling. For example, the symbol `exec_simple_query` is renamed to `exec_simple_query.lto_priv.0`, but its abstract instance is still called `exec_simple_query`.

### Compiler-Generated Copies
The `.isra.N` and `.constprop.N` copies are `DW_TAG_subprogram` DIEs, and their `DW_AT_abstract_origin` points to the abstract instance of the original function. For example, the DIE for `addFkRecurseReferenced.isra.0` points to the abstract instance of `addFkRecurseReferenced`. These copies are found in the same way as other copies, and their parameters are read from their own locations (see [Reading Function Parameters](#reading-function-parameters)).

The `.part.N` copies created by partial inlining are an exception and are not probed. The start of the function, such as the check `if (currentCommandIdUsed)` in `CommandCounterIncrement`, is an inlined copy that is probed and already reports the call. If you also probed the `.part.N` copy, the same call would be reported twice.

### Entry Address of a Copy
The uprobe for a copy is set at its first instruction. `pg-lock-tracer` uses the address from `DW_AT_entry_pc` if available, or from `DW_AT_low_pc` if not. Copies that consist of several parts, such as copies with a cold part, have `DW_AT_ranges` instead of `DW_AT_low_pc`. The out-of-line copy of `exec_simple_query` in the Debian package has the ranges `[0x4f6a10, 0x4f7166)` and `[0x1448db, 0x14491c)`, where the second range is the cold part `exec_simple_query.cold` (see [Cold Parts](#cold-parts)). In this case, `pg-lock-tracer` picks the start of the first range, because GCC lists the function entry part first. This means the probe is placed at the entry, not in the cold part.

But the first range is not always the entry point. For example, an inlined copy of `CommandCounterIncrement` has the ranges `[0x2070ba, 0x2070c1)` and `[0x2070c8, 0x2070cf)`, but its `DW_AT_entry_pc` is `0x2070c8`, which is the start of the second range. This is why `DW_AT_entry_pc` takes priority. In DWARF 5, `DW_AT_entry_pc` can also be a constant, acting as an offset to `DW_AT_low_pc`.

### Probing Merged Functions
In the Ubuntu package's debug information, `table_close` does not have any copies. The binary still includes the `table_close` symbol in its dynamic symbol table, so extensions can call it, but the debug information does not show its code. In PostgreSQL, all calls to `table_close` are now copies of `sequence_close`, which has one out-of-line copy and 705 inlined copies.

Because of this, a `pg-lock-tracer` probe can list functions that share the same code as the traced function. For `table_close`, this means `sequence_close` from `sequence.c`. If the debug information does not have a copy of the traced function, `pg-lock-tracer` probes the copies of these functions instead and reports their calls as calls to the traced function. The `table_close` symbol is still probed, and `pg-lock-tracer` shows which function each probed copy belongs to. In the Debian package, `table_close` has its own out-of-line copy, so this fallback is not needed.

{% include aligner_custom.html caption="In the Ubuntu package, all calls of table_close in PostgreSQL became copies of sequence_close. The probes at these copies and the probe on the symbol of table_close report calls of table_close, including the calls that close a sequence" images="ebpf-dwarf/merged_functions.svg" link=true %}

There is a downside to this fallback: probes on the copies of `sequence_close` also report calls when PostgreSQL closes a sequence. Because both functions use the same code, the debug information cannot distinguish between them, so closing a table and closing a sequence appear the same (see [Limitations](#limitations)).

## Reading Function Parameters
As discussed in [Abstract Instances and Copies](#abstract-instances-and-copies), each copy has its own `DW_TAG_formal_parameter` DIEs, and their `DW_AT_location` describes where the value of the parameter is stored. A location is a small program of DWARF operations (a DWARF expression), and a location list contains one expression per address range. `pg-lock-tracer` uses the expression that is valid at the entry address of the copy, since this is where the uprobe is triggered (see [Entry Address of a Copy](#entry-address-of-a-copy)). `pg-lock-tracer` translates the expression into BPF code that reads the value when the probe is triggered.

In the Debian package, the parameters of the functions traced by `pg-lock-tracer` use only two kinds of locations: 33 parameters are stored in registers, and one is a constant. The Ubuntu package, which is built with LTO, has many more copies and uses more kinds of locations. Of its 1,506 parameters, 597 are stored in registers, 713 are constants, 161 are stored in memory, 8 are computed by longer expressions, and 27 are optimized out.

### Registers
Most parameters are stored in a register (`DW_OP_regN`). The eBPF program receives the registers of the probed instruction in its context (`struct pt_regs`), so reading such a parameter is a single field access (e.g., `ctx->r9`). The register numbers in the operations are DWARF register numbers, which are defined by the ABI of each architecture and differ from the numbers in the instruction encoding. On x86_64, `DW_OP_reg1` is `%rdx`, while number 1 in the instruction encoding is `%rcx`. Therefore, `pg-lock-tracer` maps the DWARF register numbers to the fields of `struct pt_regs` for each supported architecture (see [Limitations](#limitations)).

### Constants
If the value of a parameter is known at compile time, the compiler does not store it anywhere, and the debug information contains the value itself. The inlined copy of `GrantLock` in `VirtualXactLock` in the Debian package has both a register and a constant:

```bash
$ llvm-dwarfdump --debug-info=0x009a0e51 --show-children $DEBUG_DEBIAN
0x009a0e51: DW_TAG_inlined_subroutine
              DW_AT_abstract_origin	(0x009a586a "GrantLock")
              DW_AT_entry_pc	(0x00000000004e2c49)
[...]
0x009a0e6c:   DW_TAG_formal_parameter
                DW_AT_abstract_origin	(0x009a5873 "lock")
                DW_AT_location	(0x00485057:
                   [0x00000000004e2c49, 0x00000000004e2c79): DW_OP_reg1 RDX)
[...]
0x009a0e82:   DW_TAG_formal_parameter
                DW_AT_abstract_origin	(0x009a588b "lockmode")
                DW_AT_location	(0x00485075:
                   [0x00000000004e2c49, 0x00000000004e2c79): DW_OP_lit7, DW_OP_stack_value)
```

`VirtualXactLock` always passes `ExclusiveLock` as `lockmode` (`GrantLock(proclock->tag.myLock, proclock, ExclusiveLock)`), while `lock` changes from call to call. `DW_OP_lit7` pushes the constant 7 (`ExclusiveLock`) onto the stack of the DWARF expression, and `DW_OP_stack_value` means that the value on the stack is the value of the parameter and not its address. `pg-lock-tracer` writes the constant directly into the BPF code. Some DIEs have a `DW_AT_const_value` instead of a location, which is handled the same way.

### Memory and Stack Locations
When a compiler runs out of registers, it keeps values in the stack frame of the function. For example, the inlined copy of `GrantLock` in `ProcSleep` stores `lockmode` on the stack:

```bash
$ llvm-dwarfdump --debug-info=0x00880ddc --show-children $DEBUG_UBUNTU
0x00880ddc: DW_TAG_inlined_subroutine
              DW_AT_abstract_origin	(0x0000000000ee51b5 "GrantLock")
              DW_AT_entry_pc	(0x000000000055d81e)
[...]
0x00880df6:   DW_TAG_formal_parameter
                DW_AT_abstract_origin	(0x0000000000ee51d8)
                DW_AT_location	(0x0065b503:
                   [0x000000000055d81e, 0x000000000055d874): DW_OP_fbreg -316)

0x00880e03:   DW_TAG_formal_parameter
                DW_AT_abstract_origin	(0x0000000000ee51cb "proclock")

0x00880e08:   DW_TAG_formal_parameter
                DW_AT_abstract_origin	(0x0000000000ee51be)
```

The names of `lockmode` (`0xee51d8`) and `lock` (`0xee51be`) are in the supplementary file, so `llvm-dwarfdump` does not print them. `DW_OP_fbreg -316` means the value is stored in memory at the frame base minus 316. The frame base is defined by `DW_AT_frame_base` of the containing function `ProcSleep`, which is `DW_OP_call_frame_cfa` (the _canonical frame address_, or CFA).

{% include aligner_custom.html caption="The parameter lockmode of the inlined copy of GrantLock in ProcSleep (Ubuntu package). DW_OP_fbreg -316 is relative to the frame base, which is the CFA. The call frame information in .eh_frame gives the CFA as %rbp + 16 at this address, so lockmode is stored at %rbp - 300. The stack pointer %rsp moves while the function runs, but the CFA stays fixed" images="ebpf-dwarf/stack_location.svg" link=true %}

The CFA is a fixed point in the stack frame of a function. It is the value of the stack pointer in the caller just prior to the `call` instruction. On x86_64, the `call` instruction pushes the return address onto the stack, so the return address is stored directly beneath the CFA (at CFA-8). As the function executes, the stack pointer moves (e.g., when a `push` saves a register or the function reserves space for local variables), but the CFA itself remains constant. So, it can be used as a stable reference. The CFA is not part of the debug information, as the way to compute it varies from instruction to instruction. This is described by the call frame information in the `.eh_frame` section.

The section is required at runtime for stack unwinding, so it is loaded into memory and not stripped. With `--debug-dump=frames-interp`, `readelf` prints the call frame information as a table. Each row applies from the address in the `LOC` column up to the next row. It shows the rule for computing the CFA and where the caller's registers are saved: `c-16` means at CFA-16, and `u` means the register has not been saved (yet). The `ra` column is the return address:

```bash
# PGDG for Ubuntu 24.04
$ readelf --debug-dump=frames-interp /usr/lib/postgresql/17/bin/postgres
[...]
000647d0 000000000000002c 000647d4 FDE cie=00000000 pc=000000000055c680..000000000055d885
   LOC           CFA      rbx   rbp   r12   r13   r14   r15   ra
000000000055c680 rsp+8    u     u     u     u     u     u     c-8
000000000055c685 rsp+16   u     c-16  u     u     u     u     c-8
000000000055c688 rbp+16   u     c-16  u     u     u     u     c-8
[...]
000000000055c7d0 rbp+16   c-56  c-16  c-48  c-40  c-32  c-24  c-8
```

The `FDE` line (_frame description entry_) shows that this entry covers the addresses from `0x55c680` to `0x55d885`, which is the code of `ProcSleep`, and includes the entry of the copy (`0x55d81e`).

The rule for computing the CFA changes during the first instructions of `ProcSleep`. At the entry, only the return address is on the stack, so the CFA is `%rsp + 8`. After `push %rbp`, it is `%rsp + 16`, and after `mov %rsp,%rbp`, the CFA is computed from the frame pointer (`%rbp + 16`). This rule also applies at the entry of the copy (`0x55d81e`, last row). Therefore, `lockmode` is stored in memory at `%rbp + 16 - 316 = %rbp - 300`, and the BPF program reads it with `bpf_probe_read_user()` (a BPF helper that copies memory from the traced process). The parameter `lock` has no `DW_AT_location` at all, which means that it is optimized out at this copy and cannot be read.

### Expressions
The locations so far consisted of one or two operations. Some locations are longer DWARF expressions that compute the location step by step, for example, by reading pointers from memory. In the Ubuntu package, the calls of `table_close` are copies of `sequence_close`. One of them is in `ExecuteTruncateGuts`, which closes a list of tables:

```c
foreach(cell, rels)
{
	Relation	rel = (Relation) lfirst(cell);

	table_close(rel, NoLock);
}
```

The debug information of this copy contains the following locations:

```bash
$ llvm-dwarfdump --debug-info=0x00467759 --show-children $DEBUG_UBUNTU
0x00467759: DW_TAG_inlined_subroutine
              DW_AT_abstract_origin	(0x0000000000ce1adc "sequence_close")
              DW_AT_entry_pc	(0x0000000000335dd0)
[...]
0x00467770:   DW_TAG_formal_parameter
                DW_AT_abstract_origin	(0x0000000000ce1aef)
                DW_AT_location	(0x00320ad1:
                   [0x0000000000335dca, 0x0000000000335de4): DW_OP_lit0, DW_OP_stack_value)

0x0046777d:   DW_TAG_formal_parameter
                DW_AT_abstract_origin	(0x0000000000ce1ae6)
                DW_AT_location	(0x00320ae3:
                   [0x0000000000335dca, 0x0000000000335ddb): DW_OP_breg3 RBX+0, DW_OP_const1u 0x20, DW_OP_shl, DW_OP_const1u 0x20, DW_OP_shra, DW_OP_lit3, DW_OP_shl, DW_OP_breg12 R12+16, DW_OP_deref, DW_OP_plus
                   [...])
```

`lockmode` (`0xce1aef`) is the constant `NoLock` (0). `relation` (`0xce1ae6`) is read from the list: `%rbx` contains the index of the loop (an `int` that is sign-extended by shifting it left and right by 32 bits) and is multiplied by 8 (shifted left by 3), which is the size of a list cell. `%r12` contains the `List`, and `*(%r12 + 16)` reads its elements array. The sum is the address of the list cell. As the expression does not end in `DW_OP_stack_value`, the result is the address where the value is stored rather than the value itself. `pg-lock-tracer` translates such expressions (registers, constants, arithmetic, and `DW_OP_deref`) into a C expression in which each memory access is a call to `bpf_probe_read_user()`. Other operations, such as `DW_OP_piece` for values that are split across several locations, are not supported, and the parameter is shown as unknown.

### Entry Values
A location may also be the value of a register at the point that the containing function was entered (e.g., `DW_OP_entry_value(DW_OP_reg4)` for the value of `%rsi` at entry). GCC uses this when the register has been overwritten at the copy, but the value was passed into the containing function as a parameter. This is the case when the optimized code no longer needs the value itself at the copy (e.g., it has already computed all of the things that depend on it) and is reusing the register for something else. The value is no longer readable at the copy.

To deal with this, `pg-lock-tracer` attaches an extra uprobe to the entry of the containing function, which stores the register value in a BPF map (a key-value store that BPF programs can use) per thread. The probe on the copy then reads the value from that map. In the Debian and Ubuntu packages, none of the parameters that `pg-lock-tracer` traces have an entry value. GCC makes extensive use of them, though: the location lists in the debug file of the Debian package contain `DW_OP_entry_value` about 7,000 times.

{% include aligner_custom.html caption="For DW_OP_entry_value(DW_OP_reg4), an additional probe at the entry of the containing function stores %rsi in a BPF map per thread. The probe at the inlined copy reads the value from this map, after %rsi has been overwritten" images="ebpf-dwarf/entry_values.svg" link=true %}

### From the Location to the BPF Code
For each copy, `pg-lock-tracer` generates a small BPF function that reads the parameters from their locations and then calls the handler of the traced function (the BPF function that creates the event, such as `handle_lock_grant`). This is the same handler that the probe on the symbol would call. For the inlined copies of `GrantLock` in `lock_twophase_recover` and `VirtualXactLock` in the Debian package, the following code is generated:

```c
int site_GrantLock_4e2311(struct pt_regs *ctx) {
  void *lock = (void *)ctx->r9;
  int lockmode = (int)ctx->r14;
  handle_lock_grant(ctx, lock, lockmode);
  return 0;
}

int site_GrantLock_4e2c49(struct pt_regs *ctx) {
  void *lock = (void *)ctx->dx;
  int lockmode = (int)7;
  handle_lock_grant(ctx, lock, lockmode);
  return 0;
}
```

The name of each function contains the traced function and the address of the copy. Copies that read their parameters from the same locations get the same code, so they share one BPF function. This reduces the number of BPF programs that are loaded into the kernel, each of which needs an open file descriptor.

## Using pg-lock-tracer with a Production Build
To trace a production build, first install the debug symbols for the PostgreSQL package. On Debian, you can find the `dbgsym` packages in the separate `debian-debug` repository. The [PGDG repository](https://wiki.postgresql.org/wiki/Apt) also provides these packages:

```bash
$ sudo apt install postgresql-17-dbgsym
```

Then, `pg_lock_tracer`, the lock tracer of the collection, is started in the same way as with a debug build, with the path of the binary and the PID of a backend:

```bash
$ sudo pg_lock_tracer -x /usr/lib/postgresql/17/bin/postgres -p 1234
===> Function FastPathGrantRelationLock not found in the binary (probably inlined), falling back to the DWARF debug information, this may take a while
===> GrantLock: probed on its symbol and at 5 inlined copies
===> FastPathGrantRelationLock: no symbol, probed at 1 inlined copy
[...]
```

When `pg_lock_tracer` is started, it shows where each traced function is probed. If you use `-v`, it also shows the address of each copy and where its parameters are. Every probe for a function uses the same handler, so the traced events look the same as in a debug build.

A production build needs many more probes than a debug build. In a debug build, nothing is inlined, so `pg_lock_tracer` attaches one probe to each traced function symbol: 19 probes at the function entries, plus return probes for `exec_simple_query` and `LockRelationOid`. In production builds, `FastPathGrantRelationLock` does not have a symbol, and all inlined copies are probed at their addresses:

| Build | Probes on symbols | Probes at copies | Total probes | BPF functions for the copies |
|---|---|---|---|---|
| Debug build | 21 | 0 | 21 | 0 |
| Debian package | 20 | 6 | 26 | 6 |
| Ubuntu package (LTO) | 20 | 822 | 842 | 182 |

With LTO, the probes at the copies share BPF functions. Even so, each call to a traced function triggers only one of these probes, so the number of traced events stays the same as in a debug build.

Besides `pg_lock_tracer`, `pg_spinlock_delay_tracer` also uses debug information. The other tools in the collection work with production builds without the debug information: `pg_lw_lock_tracer` uses USDT probes (static tracepoints that are compiled into PostgreSQL), and `pg_row_lock_tracer` traces `heapam_tuple_lock`, which is called through the table access method and is never inlined.

## Limitations
Debug information fixes most production build issues, but some limitations still exist:

* __Stack traces:__ Debug information does not help with stack traces. The kernel uses frame pointers to walk the stack of a user-space program and ignores DWARF call frame information. So, `pg-lock-tracer` stack traces (option `-s`) still need a build with frame pointers (see [Missing Frame Pointers](#missing-frame-pointers)).

* __No return probes for inlined copies:__ With a uretprobe, the kernel replaces the function's return address on the stack (see [eBPF and Uprobes](#ebpf-and-uprobes)). Inlined copies are not called and do not return, so there is no return address to replace. As a result, function returns are only traced at their symbol, including those renamed by LTO, like `exec_simple_query.lto_priv.0`. In `pg-lock-tracer`, this affects the `QUERY_END` event for `exec_simple_query` and `LOCK_RELATION_OID_END` for `LockRelationOid`. If a build fully inlines one of these functions, these events are missing, and `pg-lock-tracer` shows a warning at startup.

* __Duplicated code is only probed at the entry address:__ Each copy is only probed at its entry address (see [Entry Address of a Copy](#entry-address-of-a-copy)). If the compiler duplicates an inlined copy into several paths, such as when creating multiple loop versions, calls on those other paths are not traced.

* __Optimized-out parameters:__ The compiler does not always keep a parameter's value in a copy. In these cases, the debug information has no location for the parameter, so `pg-lock-tracer` cannot read it. The same happens for locations `pg-lock-tracer` cannot translate into BPF code. These parameters are shown as unknown. For example, a lock mode may be printed as `Unknown` (see [Reading Function Parameters](#reading-function-parameters)).

* __Merged functions:__ When `pg-lock-tracer` probes `sequence_close` copies for `table_close`, closing a sequence is also reported as closing a table (see [Probing Merged Functions](#probing-merged-functions)). Since both functions have the same code, neither the binary nor the debug information can distinguish them. If the debug information has no copy of a probed function and `pg-lock-tracer` does not know a function that it can be merged with, it prints a warning at startup.

* __Unprobeable instructions on arm64:__ The kernel executes the instruction replaced by the breakpoint out of line (see [eBPF and Uprobes](#ebpf-and-uprobes)). On arm64, the kernel does not allow uprobes on some instructions that cannot be executed this way, like exclusive loads and stores. A function symbol rarely starts with these instructions, but an inlined copy can start anywhere in the caller's code. If a copy cannot be probed, `pg-lock-tracer` prints a warning at startup and traces the other copies.

* __Only x86_64 and arm64 are supported:__ To read a parameter from a register, `pg-lock-tracer` maps DWARF register numbers to the registers used by the eBPF program, which differ between architectures. This mapping is available for x86_64 and arm64. On other architectures, only function symbols are probed, as before.

## Related Work
The limitation that only debug builds could be traced was a major problem for the `pg-lock-tracer` tools. I tried several approaches to solve it in recent years. The DWARF approach is the most promising one I found. I started to experiment with eBPF and DWARF in [pg_plan_alternatives](https://github.com/jnidzwetzki/pg_plan_alternatives/) to determine struct offsets automatically. In the `pg-lock-tracer` tool collection, I used the DWARF information more heavily.

DWARF debug information was designed for debuggers, but some tracing tools use it as well. So, the techniques discussed in this blog post are not new in themselves. However, apart from pgtracer (see below), I have not seen them (probing every copy of a function and reading its parameters from their DWARF locations) applied to eBPF tracing of PostgreSQL before. However, the following tools use similar approaches:

* [SystemTap](https://sourceware.org/systemtap/) has used essentially the same approach since 2007. A probe such as `process("postgres").function("GrantLock@lock.c")` is placed on every instance of `GrantLock`, including the inlined ones. SystemTap determines the entry address in the same order, skips the `.part.N` copies, and does not support return probes on inlined copies. Since version 5.6, it also resolves `DW_OP_entry_value` with an additional probe at the entry of the containing function. For parameters that the compiler stripped from a copy, it goes one step further and unwinds the stack to read the value passed by the caller, which needs a stack unwinder that `pg-lock-tracer` does not have. SystemTap also has a BPF runtime, which uses the same DWARF-based probe resolution and translates the parameter locations into BPF code. However, it is still in an early stage of development and generates a separate BPF program for each probed address.

* [`perf probe`](https://man7.org/linux/man-pages/man1/perf-probe.1.html) also uses DWARF to place uprobes at all the inlined copies of a function and to translate the location of the parameters into probe arguments.

* [GDB](https://sourceware.org/gdb/) does the same when you set a breakpoint on an inlined function: `break GrantLock` places a breakpoint at every copy, and the parameters are read from the locations of the copy. However, it resolves entry values by unwinding to the caller instead of using an extra probe.

* [bpftrace](https://github.com/bpftrace/bpftrace) reads the types of function parameters from DWARF, but it does not use the parameter locations from DWARF and does not probe inlined copies.

* Aiven's [pgtracer](https://github.com/Aiven-Open/pgtracer) is a BCC-based toolkit for tracing queries and execution plans in PostgreSQL. Its architecture is the closest to `pg-lock-tracer`. Like it, pgtracer works with production builds. It also attaches uprobes to every copy of a function, including inlined copies. It uses DWARF to determine struct offsets and reads parameters from their DWARF locations. Rather than converting these locations into BPF code and handling the reads directly in BPF, it copies parts of the stack to user space and evaluates the locations with libunwind. Register and stack locations are supported, and it also attempts to resolve entry values from the caller's frame. However, it does not support DWARF expressions that calculate a location through multiple operations, and it does not handle merged functions.

`pg-lock-tracer` translates the parameter locations into BPF code, allows copies with the same parameter locations to share a single BPF function, and falls back to merged functions (e.g., `sequence_close`), which a generic tool cannot know about.

# Conclusion
In this blog post, we discussed the challenges of tracing production PostgreSQL builds with eBPF. Missing debug symbols, inlined functions, compiler-generated names, LTO, merged functions, and parameters stored in different places can all make it hard to trace function calls and read their parameters. But DWARF debug information can solve most of these issues, making it possible to trace production builds effectively. The debug information describes every copy of a function, including inlined copies, renamed functions, and those created by LTO, as well as where each copy keeps its parameters. This means each copy can be probed at its own address and its parameters can be read from their specific locations.

To trace a production build, you only need the distribution's debug symbols, which can be installed alongside the running server, instead of a debug build. Stack traces still need frame pointers, and merged functions like `table_close` and `sequence_close` cannot be distinguished. The `pg-lock-tracer` tool now has experimental support for tracing production builds of PostgreSQL, so users can analyze locking behavior in real time without a debug build.

`pg-lock-tracer` is free and open-source software and can be found on [GitHub](https://github.com/jnidzwetzki/pg-lock-tracer). Feedback on the new DWARF-based tracing is welcome.
