# SPDX-License-Identifier: BSD-2-Clause
#
# libnikelgnss and its tools.
#
#   make                                       native build -> build/native/
#   make check                                 tests, plain and under ASan + UBSan
#   make CROSS=aarch64-linux-gnu- STATIC=1     static, for the phone -> build/aarch64-linux-gnu/
#   make CC="zig cc -target aarch64-linux-musl" STATIC=1 O=build/musl     the same with musl
#
# CAPDIR: where recordings of the link live (not published; replay tests are skipped when they
# are absent).

CROSS	?=
CC	:= $(CROSS)gcc
AR	:= $(CROSS)ar
O	?= build/$(if $(CROSS),$(patsubst %-,%,$(CROSS)),native)
CAPDIR	?= captures
QEMU	?=

CFLAGS	?= -O2 -g
WARN	:= -std=c11 -Wall -Wextra -Werror
# -ffp-contract=off: the stage-1 arithmetic must round exactly like the reference
ALL_CFLAGS = $(WARN) -ffp-contract=off -D_POSIX_C_SOURCE=200809L -Ilib -Itools $(CFLAGS) $(SAN)
LDLIBS	?= -lm

ifeq ($(STATIC),1)
LDFLAGS	+= -static
endif

# Fedora's aarch64-linux-gnu-gcc is a kernel cross compiler without a C library of its own; the
# cross glibc sits in a separate sysroot and has no libatomic/libgcc_eh (not needed here).
ifeq ($(CROSS),aarch64-linux-gnu-)
SYSROOT	?= $(firstword $(wildcard /usr/aarch64-redhat-linux/sys-root/fc*))
ifneq ($(SYSROOT),)
ifeq ($(shell $(CC) -print-file-name=libgcc_eh.a),libgcc_eh.a)
LDLIBS	:= -nodefaultlibs -Wl,--start-group -lm -lc -lgcc -Wl,--end-group
endif
endif
endif
ifneq ($(SYSROOT),)
ALL_CFLAGS += --sysroot=$(SYSROOT)
LDFLAGS	+= --sysroot=$(SYSROOT)
endif

CAPS	:= $(CAPDIR)/cap4-window-lists-200s.txt $(CAPDIR)/cap3-window-e2c-10min.txt
LIB_SRC	:= lib/frame.c lib/boot.c lib/plan.c lib/session.c
LIB_OBJ	:= $(LIB_SRC:%.c=$(O)/%.o)
TOOLS	:= $(O)/nikel-gnss-cli $(O)/nikel-gnss-replay
TESTS	:= $(O)/test_frame $(O)/test_boot $(O)/test_plan $(O)/test_session $(O)/test_replay

all: $(O)/libnikelgnss.a $(TOOLS)

$(O)/%.o: %.c lib/nikel_gnss.h tools/common.h tests/test.h tests/sim.h
	@mkdir -p $(dir $@)
	$(CC) $(ALL_CFLAGS) -c $< -o $@

$(O)/libnikelgnss.a: $(LIB_OBJ)
	rm -f $@
	$(AR) rcs $@ $^

$(O)/nikel-gnss-%: $(O)/tools/nikel-gnss-%.o $(O)/tools/common.o $(O)/libnikelgnss.a
	$(CC) $(ALL_CFLAGS) $(LDFLAGS) $^ $(LDLIBS) -o $@

$(O)/test_%: $(O)/tests/test_%.o $(O)/tools/common.o $(O)/libnikelgnss.a
	$(CC) $(ALL_CFLAGS) $(LDFLAGS) $^ $(LDLIBS) -o $@

tests: $(TESTS) $(TOOLS)

# run-tests: what "check" runs in each build directory
run-tests: tests
	@set -e; for t in $(TESTS); do echo "== $$t"; \
		env -u LD_PRELOAD CAPDIR=$(CAPDIR) $(QEMU) $$t; done
	@set -e; for c in $(CAPS); do \
		if [ -r $$c ]; then echo "== replay $$c"; \
			env -u LD_PRELOAD $(QEMU) $(O)/nikel-gnss-replay -q $$c; \
		else echo "== replay $$c: not there, skipped"; fi; done

# libubsan is not installed everywhere: fall back to trapping on undefined behaviour
SAN_FLAGS = $(shell echo 'int main(void){return 0;}' | \
	$(CC) -fsanitize=address,undefined -x c - -o /dev/null 2>/dev/null && \
	echo -fsanitize=address,undefined -fno-sanitize-recover=undefined || \
	echo -fsanitize=address -fsanitize=undefined -fsanitize-trap=undefined)

check:
	$(MAKE) run-tests
	$(MAKE) run-tests O=build/sanitize SAN="$(SAN_FLAGS) -fno-omit-frame-pointer"
	@echo "all tests passed (plain and sanitized)"

clean:
	rm -rf build

.SECONDARY:
.PHONY: all tests run-tests check clean
