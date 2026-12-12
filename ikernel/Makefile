# ikernel — the Darwin userspace kernel (Milestones 3 and 4).
#
# The kernel is a static ARM64 Linux program: it runs under qemu-user for
# testing and on an Android device in production. x18 holds the kernel thread
# pointer in guest and kernel, so it is reserved (-ffixed-x18).
#
# Run from the repository root (the ikernel/ directory holds this Makefile):
#
#   make -f ikernel/Makefile ikernel   # ARM64 build (needs python3 -m ziglang)
#   make -f ikernel/Makefile tests     # host unit tests (g++)
#   make -f ikernel/Makefile guests    # freestanding guest test programs
#   make -f ikernel/Makefile run       # build everything and run t_probe

ZIG := python3 -m ziglang
KF := ikernel/src
KSRC := $(KF)/ik_core.cpp $(KF)/ik_ipc.cpp $(KF)/ik_ipc_msg.cpp $(KF)/ik_kernel.cpp \
        $(KF)/ik_bsd.cpp $(KF)/ik_bsd_files.cpp $(KF)/ik_signal.cpp $(KF)/ik_mach.cpp \
        $(KF)/ik_world.cpp $(KF)/ik_main.cpp macho/macho.cpp
HEADS := $(KF)/ik.h $(KF)/ik_kernel.h $(KF)/ik_lx.h $(KF)/abi_tables.h macho/macho.h

AFLAGS := -target aarch64-linux-musl -static -O1 -g -ffixed-x18 -fno-stack-protector \
          -fno-exceptions -I$(KF) -I. -Imacho

all: ikernel/ikernel tests guests

ikernel/ikernel: $(KSRC) $(KF)/arch_aarch64.S $(HEADS)
	$(ZIG) c++ $(AFLAGS) $(KSRC) $(KF)/arch_aarch64.S -o ikernel/ikernel

tests: ikernel/tests/ik_ipc_test

ikernel/tests/ik_ipc_test: ikernel/tests/ik_ipc_test.cpp $(KF)/ik_core.cpp $(KF)/ik_ipc.cpp $(KF)/ik_ipc_msg.cpp $(HEADS)
	g++ -std=c++17 -Wall -Wextra -pthread -I$(KF) -I. -o $@ $^

guests:
	sh scripts/build_guests.sh

run: ikernel/ikernel guests
	./ikernel/ikernel --trace /tmp/ik-trace.jsonl ikernel/tests/guest/bin/t_probe; echo "exit=$?"

clean:
	rm -f ikernel/ikernel ikernel/tests/ik_ipc_test ikernel/tests/guest/bin/*

.PHONY: all tests guests run clean
