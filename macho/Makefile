# Makefile for the Mach-O loader core (Milestone 2).
#
# The loader core is deliberately host-buildable: it parses real iOS 7.1.2
# arm64 binaries as data, so its unit tests run on any little-endian host. The
# same translation unit is intended to be compiled into ikernel for ARM64
# Android; nothing here depends on the host CPU.
#
# License: GPL-3.0.

CXX      ?= g++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra -Werror -fno-exceptions
LDFLAGS  ?=

CORE_SRCS := macho.cpp
CORE_HDRS := macho.h

.PHONY: all test tool clean fixtures

all: macho_tool macho_test

macho_tool: macho_tool.cpp $(CORE_SRCS) $(CORE_HDRS)
	$(CXX) $(CXXFLAGS) -o $@ macho_tool.cpp $(CORE_SRCS) $(LDFLAGS)

macho_test: macho_test.cpp $(CORE_SRCS) $(CORE_HDRS)
	$(CXX) $(CXXFLAGS) -o $@ macho_test.cpp $(CORE_SRCS) $(LDFLAGS)

# Fixtures are real Apple firmware: never committed, always re-extracted by
# fetch-fixtures.sh from a locally decrypted 11D257 rootfs.
fixtures:
	@echo "run ./fetch-fixtures.sh /path/to/rootfs-hfs.img macho/fixtures"

test: macho_test
	./macho_test fixtures

clean:
	rm -f macho_tool macho_test
