CC ?= cc
CFLAGS += -O2 -g -Wall -Wextra -Wno-unknown-pragmas -I bpf
BTF ?= /sys/kernel/btf/vmlinux
all: src/warden src/parity_check
# Builds everything and checks the arithmetic. Loads nothing, so it needs no root and no KVM.
check: all
	cd ml && python3 -c 'import parity,pathlib; print(parity.check(pathlib.Path("out")))'
	src/parity_check ml/out/ebpf_jev_model.bin ml/out/parity_vectors.json
kernel/vmlinux.h:
	mkdir -p kernel
	bpftool btf dump file $(BTF) format c > $@.tmp && mv $@.tmp $@
bpf/ebpf_jev.bpf.o: bpf/ebpf_jev.bpf.c bpf/ebpf_jev_common.h kernel/vmlinux.h
	clang -O2 -g -mcpu=v3 -target bpf -D__TARGET_ARCH_x86 -I kernel -c $< -o $@
src/jev.skel.h: bpf/ebpf_jev.bpf.o
	bpftool gen skeleton $< name jev > $@.tmp && mv $@.tmp $@
src/warden: src/warden.c src/jev.skel.h bpf/ebpf_jev_common.h
	$(CC) $(CFLAGS) $< -o $@ -lbpf -lelf -lz
src/parity_check: src/parity_check.c bpf/ebpf_jev_common.h
	$(CC) $(CFLAGS) $< -o $@ -ljson-c
.PHONY: all check
