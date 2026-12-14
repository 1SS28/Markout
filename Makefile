CXX ?= c++
CXXFLAGS ?= -O2 -Wall -Wextra -pthread
STD = -std=c++20

all: tests

tests: test.cpp book.h rng.h
	$(CXX) $(STD) $(CXXFLAGS) -o $@ test.cpp

test: tests
	./tests

clean:
	rm -rf tests

.PHONY: all test clean
