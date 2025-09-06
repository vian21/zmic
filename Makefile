# Simple Makefile for zmic ALSA device lister

CC ?= gcc
CFLAGS ?= -Wall -Wextra -O2
LDFLAGS ?=
LIBS = -lasound -ljack

BUILD_DIR := build
TARGET := zmic
SRCS := main.c lib.c jack_bridge.c
OBJS := $(SRCS:%.c=$(BUILD_DIR)/%.o)

.PHONY: all run clean debug

all: $(BUILD_DIR)/$(TARGET)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/%.o: %.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) $(OBJS) -o $@ $(LDFLAGS) $(LIBS)

run: all
	./$(BUILD_DIR)/$(TARGET)

debug: CFLAGS += -g -O0 -fsanitize=address,undefined -fno-omit-frame-pointer
debug: clean all
	ASAN_OPTIONS=detect_leaks=1 ./$(BUILD_DIR)/$(TARGET)

clean:
	rm -rf $(BUILD_DIR)

format:
	clang-format -i *.c *.h

rebuild: clean all