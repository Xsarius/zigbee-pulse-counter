# Host unit tests for the channel configuration. Usage: make -C firmware/tests/channel
CC ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined

BUILD := build
SRC := test_channel.c ../../app/src/channel.c

.PHONY: test clean
test: $(BUILD)/test_channel
	./$(BUILD)/test_channel

$(BUILD)/test_channel: $(SRC) ../../app/src/channel.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ $(SRC)

clean:
	rm -rf $(BUILD)
