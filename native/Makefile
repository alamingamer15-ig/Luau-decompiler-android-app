CXX      ?= g++
CXXFLAGS ?= -std=c++20 -O2 -Wall -Wextra -Iinclude

LIB_SRCS := src/parser.cpp src/disasm.cpp src/printer.cpp src/ir.cpp src/decompiler.cpp src/engine.cpp
LIB_OBJS := $(LIB_SRCS:.cpp=.o)

.PHONY: all test clean

all: luau-decompiler

%.o: %.cpp
	$(CXX) $(CXXFLAGS) -c $< -o $@

luau-decompiler: $(LIB_OBJS) src/main.o
	$(CXX) $(CXXFLAGS) $^ -o $@

test_luau: $(LIB_OBJS) tests/test_luau.o
	$(CXX) $(CXXFLAGS) $^ -o $@

test: test_luau
	./test_luau

clean:
	rm -f $(LIB_OBJS) src/main.o tests/test_luau.o luau-decompiler test_luau
