# Binaries go in build/ because ./scheduler, ./worker and ./client would
# clash with the source folders of the same name.
# Run them with:  cd build && ./scheduler 8080 FIFO
CC      ?= gcc
CFLAGS  ?= -Wall -Wextra -g -Icommon
BUILD   := build
COMMON  := $(wildcard common/*.c)
HDRS    := $(wildcard common/*.h)

.PHONY: all clean scheduler worker client
all: scheduler worker client

scheduler: $(BUILD)/scheduler
worker:    $(BUILD)/worker
client:    $(BUILD)/client

$(BUILD)/scheduler: $(wildcard scheduler/*.c scheduler/*.h) $(COMMON) $(HDRS) | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $(filter %.c,$^) -lcrypto

$(BUILD)/worker: $(wildcard worker/*.c worker/*.h) $(COMMON) $(HDRS) | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $(filter %.c,$^) -lcrypto

$(BUILD)/client: $(wildcard client/*.c client/*.h) $(COMMON) $(HDRS) | $(BUILD)
	$(CC) $(CFLAGS) -o $@ $(filter %.c,$^)

$(BUILD):
	mkdir -p $(BUILD)

clean:
	rm -rf $(BUILD)