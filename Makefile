CXX      ?= g++
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra -Wpedantic -Wconversion
CPPFLAGS += -Iinclude
LDLIBS   += -pthread

SRC  = src/segment.cpp src/shard.cpp src/index.cpp src/update_log.cpp
HDRS = $(wildcard include/minisearch/*.hpp)

all: test_minisearch bench_minisearch

test_minisearch: $(SRC) tests/test_main.cpp $(HDRS)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(SRC) tests/test_main.cpp -o $@ $(LDLIBS)

bench_minisearch: $(SRC) bench/bench.cpp $(HDRS)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(SRC) bench/bench.cpp -o $@ $(LDLIBS)

test: test_minisearch
	./test_minisearch

# Same tests under AddressSanitizer + UndefinedBehaviorSanitizer, and under
# ThreadSanitizer (data races between concurrent readers and the writer).
test-asan:
	$(CXX) $(CPPFLAGS) -std=c++17 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all \
	    $(SRC) tests/test_main.cpp -o test_asan $(LDLIBS) && ./test_asan
test-tsan:
	$(CXX) $(CPPFLAGS) -std=c++17 -O1 -g -fsanitize=thread \
	    $(SRC) tests/test_main.cpp -o test_tsan $(LDLIBS) && ./test_tsan

bench: bench_minisearch
	./bench_minisearch

clean:
	rm -f test_minisearch bench_minisearch test_asan test_tsan

.PHONY: all test test-asan test-tsan bench clean
