# Host unit tests for the pulse state machine. Usage: make -C firmware/tests/pulse_fsm
CC ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -Werror -O1 -g -fsanitize=address,undefined

BUILD := build
SRC := test_pulse_fsm.c ../../app/src/pulse_fsm.c

.PHONY: test clean
test: $(BUILD)/test_pulse_fsm
	./$(BUILD)/test_pulse_fsm

$(BUILD)/test_pulse_fsm: $(SRC) ../../app/src/pulse_fsm.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -o $@ $(SRC)

clean:
	rm -rf $(BUILD)
