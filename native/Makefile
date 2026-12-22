CXX      ?= g++
AR       ?= ar
CXXFLAGS ?= -std=c++20 -O2 -fPIC -Wall -Wextra -Iinclude

LIB_SRCS := src/parser.cpp src/disasm.cpp src/printer.cpp src/ir.cpp src/decompiler.cpp src/engine.cpp src/c_api.cpp src/naming.cpp
LIB_OBJS := $(LIB_SRCS:.cpp=.o)

.PHONY: all lib shared cli test clean

# Default target builds static library (libluau_dec.a) rather than a Linux executable.
all: lib

lib: libluau_dec.a

shared: libluau_dec.so

cli: luau-decompiler

%.o: %.cpp
	$(CXX) $(CXXFLAGS) -c $< -o $@

libluau_dec.a: $(LIB_OBJS)
	$(AR) rcs $@ $^

libluau_dec.so: $(LIB_OBJS)
	$(CXX) $(CXXFLAGS) -shared $^ -o $@

luau-decompiler: libluau_dec.a src/main.o
	$(CXX) $(CXXFLAGS) src/main.o libluau_dec.a -o $@

test_luau: libluau_dec.a tests/test_luau.o
	$(CXX) $(CXXFLAGS) tests/test_luau.o libluau_dec.a -o $@

test: test_luau
	./test_luau

clean:
	rm -f $(LIB_OBJS) src/main.o tests/test_luau.o libluau_dec.a libluau_dec.so luau-decompiler test_luau
