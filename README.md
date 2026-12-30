# BloodVM

**Boot an x86-64 Linux kernel directly on KVM and watch its first serial writes.** BloodVM is a single-vCPU virtual machine monitor written in Blood with a Linux C bridge. It loads Alpine into 512 MiB of guest RAM and opens a BusyBox shell. The host CPU executes guest instructions. Blood handles the boot layout and models the serial port.

[Boot walkthrough](docs/internals.md) · [Loader and UART](main.blood) · [KVM bridge](kvm.c) · [Guest init](guest/init)

```text
Linux ttyS0  →  x86 OUT  →  KVM_EXIT_IO  →  Blood COM1  →  host terminal
Linux ttyS0  ←  IRQ4     ←  KVM_IRQ_LINE ←  Blood COM1  ←  keyboard
```

The guest starts as root and lives entirely in memory. Powering down discards changes. The board has no disk, network or graphics adapter. This experimental monitor is intended for trusted images.

## Requirements

- x86-64 Linux with read/write access to `/dev/kvm`.
- [Blood 0.0.27](https://github.com/anomalyco/blood/releases/tag/v0.0.27), Clang 16+, GNU Make 4.3+ and Linux userspace headers including `linux/kvm.h`.
- Bash, GNU coreutils, findutils, tar, cpio, gzip, curl and CA certificates. The console tests also use Python 3.

## Boot Alpine

Run these commands from the directory containing `kvm.c`.

```sh
blood --version
test -r /dev/kvm && test -w /dev/kvm && echo 'KVM accessible'
make run
```

Fastfetch runs automatically. At the guest prompt, try `uname -m`, `cat /proc/cmdline` and `cat /proc/interrupts`. Look for the serial interrupt on IRQ4. Type **exit** to stop the VM or press **Ctrl+]** to disconnect. Ctrl+C goes to the guest.

The first build needs internet access to fetch Alpine. Later boots use local files. The Makefile uses Blood's development build because Blood warned about optimized builds with the installed Clang 23.1.4. The build downloads a checksum-pinned Alpine 3.23.8 base and resolves signed packages from the 3.23 branch. Kernel and fastfetch revisions may change as that branch updates. Preserve both image files together to repeat an exact guest boot.

## Verify the boot

| Command | What it exercises |
| --- | --- |
| `make test` | Blood checks, lint, three unit tests and C diagnostics. Works without KVM. |
| `make -B image` | Rebuild the guest from Alpine repositories. |
| `make smoke` | Boot with verbose logs, check guest fastfetch output and detect panics. |
| `make verify` | Run all tests, including two interactive boots on pseudo-terminals. |
| `BLOODVM_TRACE=1 make run` | Print load addresses and serial activity to host stderr. |

The smoke test writes `build/boot.log`. A successful run included these lines.

```text
BloodVM | Alpine 3.23.8 | 6.18.71-0-virt
OS: Alpine Linux v3.23 x86_64
Kernel: Linux 6.18.71-0-virt
Uptime: 1 second
Shell: sh
```

The interactive test also ran `fastfetch --version` and saw fastfetch 2.56.0. CPU naming, uptime and available RAM depend on the host and guest boot.

## See a VM exit in action

Run `BLOODVM_TRACE=1 make smoke` and compare the counters with `BLOODVM_TRACE=1 make run` after typing `exit`. Linux sends its verbose boot messages through COM1 during the smoke test. Each byte can trigger several port accesses as the driver checks the UART, writes the byte and handles interrupts. This is why counting serial writes alone cannot tell you how many times control returned to the monitor.

## Read the code

Start with [From reset to the shell](docs/internals.md) for a walkthrough of Linux boot, memory layout, KVM exits and the path of a keystroke.

| Source | Responsibility |
| --- | --- |
| [main.blood](main.blood) | Decode the kernel image, build boot parameters, load guest RAM, dispatch exits and model COM1. |
| [kvm.c](kvm.c) | Map memory, configure CPU registers, issue KVM ioctls, manage the terminal and transfer bytes. |
| [guest/image.sh](guest/image.sh) | Verify the base, install packages and pack the initramfs. |
| [guest/init](guest/init) | Run as guest PID 1, mount filesystems, start fastfetch and the shell. |
| [tests/console.py](tests/console.py) | Drive the guest through a PTY and check that host terminal settings survive. |

## If boot stalls

- **Cannot open /dev/kvm** — Check device permissions and host virtualization support. A container or editor sandbox may hide the device. Run from a host terminal with KVM access.
- **No console** — Run `make smoke` and inspect `tail -60 build/boot.log`. Look for Linux registering ttyS0 on IRQ4, then launching /init.
- **Interrupted during raw mode** — If the process was forcibly killed, type `stty sane` and press Ctrl+J in that terminal.
- **Image download fails** — Verify the host clock, CA certificates and Alpine mirror access. Keep APK signature checks enabled.
