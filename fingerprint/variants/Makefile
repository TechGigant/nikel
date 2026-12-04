# SPDX-License-Identifier: Apache-2.0
# Native (PC) build of the research copy: make [PFFFT=...]; output in build/.
# PFFFT: a checkout of LineageOS's external/pffft (make PFFFT=/path/to/external/pffft)
PFFFT ?= ../../../external/pffft
ORIG ?= ../android/hal/core
B := build
CFLAGS ?= -O2 -std=gnu11 -Wall -Wextra -Wno-unused-parameter -Werror
LIBS := -lm -lpthread
SENSOR := nfp_sensor.c nfp_sensor_goodix.c nfp_sensor_fpc.c nfp_sensor_icn.c nfp_match.c
HDRS := nfp_sensor.h nfp_sensor_priv.h nfp_match.h

all: $(B)/test_match $(B)/test_match_orig $(B)/test_sensor $(B)/nfp_variant_tool

$(B):
	mkdir -p $@

$(B)/pffft.o: $(PFFFT)/pffft.c | $(B)
	$(CC) -O2 -w -I$(PFFFT) -c $< -o $@
$(B)/pffft_common.o: $(PFFFT)/pffft_common.c | $(B)
	$(CC) -O2 -w -I$(PFFFT) -c $< -o $@
FFT := $(B)/pffft.o $(B)/pffft_common.o

$(B)/test_match: test_match.c nfp_match.c nfp_match.h $(FFT)
	$(CC) $(CFLAGS) -DNFP_PARAM -I$(PFFFT) -I. -o $@ test_match.c nfp_match.c $(FFT) $(LIBS)
# the original library, for the comparison (its own warnings are not ours)
$(B)/test_match_orig: test_match.c $(ORIG)/nfp_match.c $(FFT)
	$(CC) -O2 -std=gnu11 -I$(PFFFT) -I$(ORIG) -o $@ test_match.c $(ORIG)/nfp_match.c $(FFT) $(LIBS)
$(B)/test_sensor: test_sensor.c $(SENSOR) $(HDRS) $(FFT)
	$(CC) $(CFLAGS) -I$(PFFFT) -I. -o $@ test_sensor.c $(SENSOR) $(FFT) $(LIBS)
$(B)/nfp_variant_tool: nfp_variant_tool.c $(SENSOR) $(HDRS) $(FFT)
	$(CC) $(CFLAGS) -I$(PFFFT) -I. -o $@ nfp_variant_tool.c $(SENSOR) $(FFT) $(LIBS)

check: all
	$(B)/test_match_orig > $(B)/orig.txt
	$(B)/test_match > $(B)/new.txt
	cmp $(B)/orig.txt $(B)/new.txt && echo "matcher: identical to the original at 108 x 88"
	$(B)/test_match 112 88 3
	for t in none fpc icn; do $(B)/test_sensor $$t > $(B)/sensor-$$t.txt || exit 1; done
	tail -n 7 $(B)/sensor-fpc.txt $(B)/sensor-icn.txt

.PHONY: all check
