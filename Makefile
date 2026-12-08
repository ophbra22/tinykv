CXX ?= g++
CXXFLAGS ?= -O2 -g
BUILD_DIR ?= build
SOURCES := src/main.cpp src/resp.cpp src/store.cpp
HEADERS := src/resp.hpp src/store.hpp

.PHONY: all test sanitize
all: $(BUILD_DIR)/tinykv
$(BUILD_DIR)/tinykv: $(SOURCES) $(HEADERS)
	mkdir -p $(BUILD_DIR)
	$(CXX) $(CPPFLAGS) -std=c++20 -Wall -Wextra -Wpedantic $(CXXFLAGS) $(SOURCES) $(LDFLAGS) -o $@
test: all
	python3 tests/integration.py $(BUILD_DIR)/tinykv
sanitize:
	$(MAKE) BUILD_DIR=build-sanitize CXXFLAGS="-O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer -fno-pie" LDFLAGS="-fsanitize=address,undefined -no-pie" test
