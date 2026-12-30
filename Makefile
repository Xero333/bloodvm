.PHONY: all image run test smoke verify
all: build/bloodvm image

build/bloodvm: main.blood kvm.c package.blood
	mkdir -p build
	blood build --dev -o $@

image: build/vmlinuz build/initramfs.gz

build/vmlinuz build/initramfs.gz &: guest/image.sh guest/init
	bash guest/image.sh

run: all
	./build/bloodvm

test:
	blood check
	blood lint
	blood test
	clang -Wall -Wextra -Werror -fsyntax-only kvm.c

smoke: all
	timeout 30 ./build/bloodvm --smoke >build/boot.log
	grep -F 'Hypervisor detected: KVM' build/boot.log
	grep -F 'OS: Alpine Linux' build/boot.log
	grep -F 'Kernel: Linux' build/boot.log
	grep '^Memory:' build/boot.log
	grep -F 'BLOODVM_FASTFETCH_OK' build/boot.log
	! grep -F 'Kernel panic' build/boot.log

verify: test smoke
	python3 tests/console.py
