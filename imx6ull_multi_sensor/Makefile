# 用户态工程。已把交叉编译器加入 PATH 时，TOOLCHAIN_DIR 留空即可。
# 也可以填入 arm-linux-gnueabihf-gcc 所在的 bin 目录或在 make 命令行指定。
TOOLCHAIN_DIR ?=
CROSS_COMPILE ?= arm-linux-gnueabihf-
CC := $(if $(strip $(TOOLCHAIN_DIR)),$(TOOLCHAIN_DIR)/)$(CROSS_COMPILE)gcc
HOSTCC ?= gcc
OUTPUT_DIR ?= .
BUILD_DIR := build/target
TEST_DIR := build/tests
TARGET := $(OUTPUT_DIR)/multi_sensor
CPPFLAGS += -Iinclude -D_FILE_OFFSET_BITS=64
CFLAGS ?= -O2 -g
WARN := -std=gnu99 -Wall -Wextra -Wformat=2 -pthread
LDLIBS += -pthread -lrt

SOURCES := $(wildcard src/*.c)
OBJECTS := $(patsubst src/%.c,$(BUILD_DIR)/%.o,$(SOURCES))
HEADERS := $(wildcard include/*.h)

.PHONY: all build clean test
all: $(TARGET)
build: all

$(TARGET): $(OBJECTS)
	mkdir -p "$(OUTPUT_DIR)"
	$(CC) $(LDFLAGS) -o "$@" $^ $(LDLIBS)

$(BUILD_DIR)/%.o: src/%.c
	mkdir -p "$(@D)"
	$(CC) $(CPPFLAGS) $(CFLAGS) $(WARN) -MMD -MP -c $< -o $@

-include $(OBJECTS:.o=.d)

# 测试与目标程序分开生成，电脑上的 Linux 无需接开发板。
$(TEST_DIR)/test_sync: tests/test_sync.c src/sync.c src/ring_buffer.c $(HEADERS)
	mkdir -p "$(@D)"
	$(HOSTCC) $(CPPFLAGS) $(WARN) $(filter %.c,$^) -o $@

$(TEST_DIR)/test_display: tests/test_display.c src/framebuffer.c src/font.c $(HEADERS)
	mkdir -p "$(@D)"
	$(HOSTCC) $(CPPFLAGS) $(WARN) $(filter %.c,$^) -o $@

$(TEST_DIR)/test_ap: tests/test_ap.c src/ap3216c.c src/timestamp.c $(HEADERS)
	mkdir -p "$(@D)"
	$(HOSTCC) $(CPPFLAGS) $(WARN) -Dread=ap_mock_read $(filter %.c,$^) -o $@ -lrt

$(TEST_DIR)/capture_mock: $(filter-out src/camera.c src/ap3216c.c,$(SOURCES)) tests/fake_devices.c $(HEADERS)
	mkdir -p "$(@D)"
	$(HOSTCC) $(CPPFLAGS) $(WARN) $(filter %.c,$^) -o $@ $(LDLIBS)

test: $(TEST_DIR)/test_sync $(TEST_DIR)/test_ap $(TEST_DIR)/test_display $(TEST_DIR)/capture_mock
	$(TEST_DIR)/test_sync
	$(TEST_DIR)/test_ap
	$(TEST_DIR)/test_display
	python3 tests/test_capture.py $(TEST_DIR)/capture_mock

clean:
	rm -f $(OBJECTS) $(OBJECTS:.o=.d) "$(TARGET)"
	rm -f $(TEST_DIR)/test_sync $(TEST_DIR)/test_ap $(TEST_DIR)/test_display $(TEST_DIR)/capture_mock
