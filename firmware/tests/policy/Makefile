# Host unit tests for policy.c and ch_cfg_valid(). Usage: make -C firmware/tests/policy
CC ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined

BUILD := build
SRC := test_policy.c ../../app/src/policy.c ../../app/src/channel.c

.PHONY: test clean
test: $(BUILD)/test_policy
	./$(BUILD)/test_policy

$(BUILD)/test_policy: $(SRC) ../../app/src/policy.h ../../app/src/channel.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ $(SRC)

clean:
	rm -rf $(BUILD)
