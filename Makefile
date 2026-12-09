CXX ?= g++
FUZZ_SECONDS ?= 30
CXXFLAGS ?= -O2 -g
BUILD_DIR ?= build
SOURCES := src/main.cpp src/resp.cpp src/store.cpp
HEADERS := src/resp.hpp src/store.hpp

.PHONY: all test sanitize fuzz
all: $(BUILD_DIR)/tinykv
$(BUILD_DIR)/tinykv: $(SOURCES) $(HEADERS)
	mkdir -p $(BUILD_DIR)
	$(CXX) $(CPPFLAGS) -std=c++20 -Wall -Wextra -Wpedantic $(CXXFLAGS) $(SOURCES) $(LDFLAGS) -o $@
test: all
	python3 tests/integration.py $(BUILD_DIR)/tinykv
sanitize:
	$(MAKE) BUILD_DIR=build-sanitize CXXFLAGS="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-pie" LDFLAGS="-fsanitize=address,undefined -no-pie" test
fuzz:
	mkdir -p build-fuzz/corpus
	clang++ -std=c++20 -g -O1 -fsanitize=fuzzer,address,undefined tests/fuzz_parse.cpp src/resp.cpp -o build-fuzz/fuzz_parse
	./build-fuzz/fuzz_parse -max_total_time=$(FUZZ_SECONDS) -artifact_prefix=build-fuzz/ build-fuzz/corpus tests/fuzz_seeds
