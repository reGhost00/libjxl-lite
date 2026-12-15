# Build the slim, embeddable Hoard allocator.
#
#   make            -- build libhoard_slim.a and the test binary
#   make test       -- build and run the functional tests
#   make bench      -- build and run the throughput benchmark
#   make clean
#
# Requires a C++17-or-later compiler (C++20 recommended; the upstream code
# uses std::atomic_ref and other C++20 facilities).

CXX      ?= g++
AR       ?= ar
CXXSTD   ?= -std=c++20
OPT      ?= -O2
CXXFLAGS ?= $(CXXSTD) $(OPT) -fPIC -Wall -Wextra -Wno-attributes
CPPFLAGS += -D_REENTRANT=1 -DNDEBUG -Isrcs -I.

# Debug builds enable the assertions in the heap layers. Upstream forces
# NDEBUG off in every configuration, which silently disables every
# invariant check in the allocator; do not repeat that. `make DEBUG=1`.
ifeq ($(DEBUG),1)
CXXFLAGS := $(CXXSTD) -O0 -g -fPIC -Wall -Wextra -Wno-attributes
CPPFLAGS := $(filter-out -DNDEBUG,$(CPPFLAGS)) -DHOARD_DEBUG=1
endif

LIB      := libhoard_slim.a
CORE_OBJ := build/hoard_core.o
PLAT_OBJ := build/platform.o

UNAME_S := $(shell uname -s)
ifeq ($(UNAME_S),Linux)
PLAT_SRC := srcs/linux.cc
else ifeq ($(UNAME_S),Darwin)
PLAT_SRC := srcs/darwin.cc
else
PLAT_SRC := srcs/windows.cc
endif

.PHONY: all test bench clean

all: $(LIB) build/test_alloc

$(LIB): $(CORE_OBJ) $(PLAT_OBJ)
	$(AR) rcs $@ $^

$(CORE_OBJ): srcs/hoard_core.cc srcs/hoard_core.h alloc.h
	@mkdir -p build
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -c $< -o $@

$(PLAT_OBJ): $(PLAT_SRC) srcs/hoard_core.h alloc.h
	@mkdir -p build
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -c $< -o $@

build/test_alloc: tests/test_alloc.cc $(LIB) alloc.h
	@mkdir -p build
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -pthread $< $(LIB) -o $@

build/bench: tests/bench.cc $(LIB) alloc.h
	@mkdir -p build
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) -pthread $< $(LIB) -o $@

test: build/test_alloc
	./build/test_alloc

bench: build/bench
	./build/bench

clean:
	rm -rf build $(LIB)
