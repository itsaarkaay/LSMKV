CXX      := g++
CXXFLAGS := -std=c++17 -O2 -Wall -Wextra -pthread -I./src
LDFLAGS  := -lpthread

SRC_DIR := src
OBJ_DIR := build

SRCS := $(wildcard $(SRC_DIR)/*.cpp)
OBJS := $(patsubst $(SRC_DIR)/%.cpp, $(OBJ_DIR)/%.o, $(SRCS))
TARGET := lsmkv

.PHONY: all clean test run

all: $(TARGET)

$(OBJ_DIR):
	mkdir -p $(OBJ_DIR)

$(OBJ_DIR)/%.o: $(SRC_DIR)/%.cpp | $(OBJ_DIR)
	$(CXX) $(CXXFLAGS) -c $< -o $@

$(TARGET): $(OBJS)
	$(CXX) $(CXXFLAGS) $^ -o $@ $(LDFLAGS)
	@echo "✓ Built $(TARGET)"

# Self-test, then kill the server repeatedly and check nothing is lost
test: $(TARGET)
	@rm -rf ./test_data
	./$(TARGET) --test
	python3 tests/crash_test.py

# Run the server (default port 7379)
run: $(TARGET)
	./$(TARGET) --port 7379 --data ./data

clean:
	rm -rf $(OBJ_DIR) $(TARGET) test_data data

# Quick benchmark using netcat (requires server running)
bench:
	@echo "PUT 10000 keys..."
	@for i in $$(seq 1 10000); do echo "PUT bench:$$i value_$$i"; done \
	  | nc -q1 127.0.0.1 7379 > /dev/null
	@echo "GET 10000 keys..."
	@for i in $$(seq 1 10000); do echo "GET bench:$$i"; done \
	  | nc -q1 127.0.0.1 7379 | grep -c "^VALUE" || true
