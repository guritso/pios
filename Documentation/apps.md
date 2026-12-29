# Build a PiOS application

A PiOS app is a static little-endian ARM ELF32 executable for the PiOS syscall ABI. Use ARMv5TE code for the ARM926EJ-S; a Linux ARM executable, shared library or firmware image is not a PiOS app.

## Start with a working example

From the kernel checkout:

```sh
make build/hello.elf
llvm-readelf -h -l build/hello.elf
```

[Hello](../usr/app_hello.c) writes to stdout and exits using [the userspace headers](../usr/user.h). The target uses Clang, LLD and [the user linker script](../arch/arm/user.ld); it does not need a handset or signing key. The resulting ELF is an app, not a catalog entry. If you put it at `/sd/hello.elf` on your own test card, run `/sd/hello.elf` in PiOS. To distribute it as `/bin/hello`, use a [signed repository](repository-v1.md) and [pkg](pkg.md).

| What runs | Where to read the source |
| --- | --- |
| Resident `/bin/sh` | [usr/shell_user.c](../usr/shell_user.c). Each terminal gets its own shell. [Shell features](sessions.md). |
| Resident utilities | [usr/applets.c](../usr/applets.c) and [command names](../include/pios/applets.def). Most names dispatch from one embedded ELF by `argv[0]`; each invocation is a separate process. |
| Example installable ELFs | [hello](../usr/app_hello.c), [bench](../usr/app_bench.c), [pkg](../usr/app_pkg.c), [sky](../usr/app_sky.c). |
| Optional desktop, terminal and other apps | Separate application checkout. Tests look in `../pios-repository/apps` by default; set `PIOS_APPS` to a compatible apps directory. These sources and a signed catalog are not shipped here. |

`make app-catalog` builds **unsigned development fixtures** for the legacy bridge. It neither signs nor publishes an index and does not configure the normal PAN emulator. The native C simulator uses [a host shell](../usr/shell.c); use the ARM emulator to test ELF loading, syscalls, job control or graphics.

## Argument ABI

- Link at `0x00400000`. The user virtual range spans 4 MiB, including program, stack and dynamic mappings; that is an address range, not a RAM allocation. The loader accepts static `ET_EXEC` with an entry in executable file-backed bytes and rejects dynamic loading. See [ELF paging](elf-paging.md).
- At `_start(int argc, char **argv, char **envp)`, `r0`, `r1`, `r2` hold those three arguments. The stack is eight-byte aligned. Both pointer vectors end in NULL. There is no C caller to return to: call `sys_exit(status)`. To use the supplied environment helpers, link [usr/user_rt.c](../usr/user_rt.c) and call `env_init(envp)`.
- `spawnve(path, argc, argv, envp)` creates a child; `execve(path, argv, envp)` replaces the caller in the same PID. Malformed pointers or a failed allocation do not replace a running image. For syscalls, the number is in `r7`; see [proc.h](../include/pios/proc.h) and [kernel/proc.c](../kernel/proc.c).
- The kernel sizes startup vectors from the supplied strings, available memory and virtual space. The *resident shell parser* has a 12-word and 512-byte decoded buffer per stage; the supplied *environment helper* stores up to 24 entries/640 bytes. Neither is a kernel-wide limit on native exec.
- Declare a signed app's version once at file scope with `PIOS_PACKAGE_VERSION("1.0.0");` from [bin.h](../include/pios/bin.h). The aligned 16-byte record must match the signed index version. An ELF recognized by [file](file.md) is not necessarily loadable or authenticated.
