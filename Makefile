CXX ?= g++
CXXFLAGS ?= -std=c++20 -Wall -Wextra -O2

test_rtx4000: test_rtx4000.cpp rtx4000.cpp rtx4000.hpp
	$(CXX) $(CXXFLAGS) -o $@ test_rtx4000.cpp rtx4000.cpp

.PHONY: test
test: test_rtx4000
	./test_rtx4000

.PHONY: clean
clean:
	rm -f test_rtx4000