# From reset to the shell

The easiest way to understand BloodVM is to follow two bytes. The first is a byte of machine code at guest address 16 MiB. The second is a character from your keyboard, delivered to a Linux process through an emulated UART.

```text
  HOST                                         GUEST
  main.blood ── bvm_write ───── guest RAM ──► compressed Linux
      │                             ▲               │
      │                             │           unpack /init
      │                             │               │
      ├── bvm_step ── KVM_RUN ──────┴────────► vCPU executes
      │                ▲                            │
      │                └────── KVM_EXIT_IO ────── IN / OUT
      │                                             ▲
      └── COM1 register state ── KVM_IRQ_LINE ─── IRQ4
```

## 1. Assemble a bootable pair

[The image recipe](../guest/image.sh) downloads Alpine's x86-64 minirootfs, verifies its SHA-256 digest and unpacks it in a temporary directory. The host runs the verified Alpine musl loader and apk executable with that directory as the package root. APK checks package signatures. Package scripts are disabled because the build supplies its own initramfs.

The recipe takes two products from the tree.

- `build/vmlinuz` is the Linux bzImage from Alpine's linux-virt package.
- `build/initramfs.gz` is a gzip-compressed newc archive of the root filesystem with our executable /init. The archive records root ownership. It omits /boot and loadable kernel modules because this machine uses built-in drivers.

Using an initramfs solves a bootstrapping problem. Linux can reach the shell before we implement a disk controller. The tradeoff is that every file lives in guest memory and each boot starts fresh. The package database still lists kernel files omitted from the archive.

## 2. Build the machine

In [kvm.c](../kvm.c), `bvm_create` opens /dev/kvm and checks the API version. The system descriptor creates a VM descriptor. The VM owns a memory slot, in-kernel interrupt controllers, a programmable interval timer and a vCPU. The vCPU descriptor exposes a shared `struct kvm_run` mapping for exits and responses.

There are two distinct mappings. The 512 MiB anonymous mapping holds guest physical memory. The much smaller shared mapping describes the current vCPU exit. KVM translates guest physical addresses into the former. It uses offsets into the latter for port data.

The monitor requests KVM's supported CPUID leaves and filters an inconsistent SSBD feature bit when SPEC_CTRL is missing. This avoids a Linux CPU feature dependency warning observed during bring-up. The resulting CPU model can have a generic name in fastfetch.

## 3. Enter Linux directly

[Blood's loader](../main.blood) follows the [Linux x86 boot protocol](https://docs.kernel.org/arch/x86/boot.html). It checks the boot signature, HdrS marker, protocol version and relocation flags. It skips the real-mode setup area using `(setup_sects + 1) * 512`. A zero setup_sects means four setup sectors. On the tested kernel the value was 31, so executable payload bytes began at file offset 16,384.

| Guest physical address | Contents |
| --- | --- |
| 0x00000500 | Global descriptor table with flat 32-bit code and data descriptors |
| 0x00007000 | 4 KiB Linux boot_params page, also called the zero page |
| 0x00020000 | NUL-terminated kernel command line |
| 0x0009fc00 through 0x000fffff | Legacy hole excluded from the E820 RAM map |
| 0x01000000 | Compressed kernel entry, aligned to 16 MiB |
| (512 MiB − archive length) rounded down to 4 KiB | Compressed initramfs |
| 0x20000000 | First address beyond RAM |

The page at 0x7000 copies the kernel setup header and patches the loader ID, entry, initramfs address and size, command line pointer and two E820 ranges. E820 tells Linux which physical ranges it may allocate. The host mapping itself spans the entire 512 MiB.

`bvm_start` enables protected mode with CR0.PE, leaves paging off, sets CS to selector 0x10 and data segments to 0x18, and sets EFLAGS to 2. EIP points at the payload and ESI points at boot_params. The 64-bit Alpine kernel starts through its **32-bit entry point**. Linux handles the switch to long mode and the rest of decompression. No BIOS or GRUB runs.

This loader targets the supplied Alpine image. Its fixed addresses and size limits assume that kernel's alignment, decompression workspace and command line capacity. It is not a general bzImage validator.

## 4. Cross the host–guest boundary

Every call to `KVM_RUN` lets the CPU execute guest instructions until KVM needs userspace assistance or a signal interrupts the call. The [KVM API](https://docs.kernel.org/virt/kvm/api.html) describes the exit union and how the next entry completes a pending port access.

For a Linux console write, follow this sequence in the source.

1. The guest 8250 driver checks the UART line status at 0x3fd. KVM returns an input exit.
2. Blood reads register 5. Bits 5 and 6 report that both transmitter stages are empty. Bit 0 says whether an input byte is available.
3. `bvm_reply` fills the shared byte at the exit's data offset. On re-entry KVM completes the IN instruction.
4. Linux issues OUT to 0x3f8. Blood passes the byte to host stdout. The transmitter becomes empty immediately, so the model can request another transmit interrupt.

The UART implements the subset Linux probes as a 16450. It tracks interrupt enable and identification, line and modem control, scratch storage and a one-byte receiver. The divisor latch gates register access, but there is no baud-rate simulation or FIFO. Unimplemented port and MMIO reads return all ones. Unimplemented writes are ignored.

### Follow a keystroke

A guest waiting for input can halt inside KVM. In interactive mode a 10 ms host timer interrupts KVM_RUN so Blood can poll stdin without a second thread. If the receiver is empty, the next byte enters it. With receive interrupts enabled, Blood asserts IRQ4. Linux reads the interrupt identification register, then reads the data register. That drains the receiver and allows the interrupt line to fall. The Linux tty layer delivers the character to the shell.

This design favors clarity. It handles roughly one input byte per tick, so long pastes can take time. Ctrl+] is intercepted by the host. Normal exit makes /init request a reboot. The kernel's reboot=k path writes 0xfe to port 0x64, which Blood treats as the end of the session. Process exit releases the KVM descriptors and mappings.

## 5. Prove what actually ran

[Guest PID 1](../guest/init) mounts devtmpfs, procfs, sysfs and devpts. It connects the console to ttyS0 and runs the Alpine fastfetch executable. This gives fastfetch the guest kernel's /proc and /sys views. Some memory is reserved by Linux, so fastfetch reports less than the mapped 512 MiB.

`make smoke` saves verbose serial output. It requires a KVM detection line, guest OS, kernel, memory report and a success marker printed after fastfetch returns successfully. It rejects a kernel panic. This last check matters because the panic path can request the same reboot as a successful run. The PTY tests then boot twice more, type a command, and verify both ways of leaving the console.

Try comparing two runs:

```sh
BLOODVM_TRACE=1 make smoke
BLOODVM_TRACE=1 make run
```

One verbose run recorded 15,128 COM1 reads, 14,708 writes and 235 IRQ4 assertions. The quiet interactive boot handled far fewer port writes. The counters include UART control traffic, so a write count is not a character count. IRQ assertions count rising edges, not every guest interrupt handler invocation.

## Where to go next

A useful next device is a virtio block transport backed by a disposable file. That would introduce guest descriptor chains, bounds checking, completion interrupts and an actual persistent root filesystem. The current VM deliberately has no disk or network backend, no ACPI tables and no PCI bus. Treat guest code and terminal output as trusted during experiments.
