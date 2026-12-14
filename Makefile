# SafeReflex QNX SDP 8.0 Makefile (ntox86_64 default, overridable via ARCH=aarch64le)
ARCH ?= x86_64
VFLAG = gcc_ntox86_64
ifeq ($(ARCH),aarch64le)
  VFLAG = gcc_ntoaarch64le
endif

CC      := qcc
CFLAGS  := -V$(VFLAG) -O2 -Wall -Wextra -I qnx/include -I qnx/common
LDFLAGS := -lm
SOCKLIB := -lsocket

BUILD_DIR := build/$(ARCH)
COMMON_SRC := qnx/common/rt_utils.c
COMMON_OBJ := $(BUILD_DIR)/rt_utils.o

TARGETS := \
	$(BUILD_DIR)/sensor_rm \
	$(BUILD_DIR)/actuator_rm \
	$(BUILD_DIR)/reflex_core \
	$(BUILD_DIR)/ai_planner \
	$(BUILD_DIR)/ha_guardian \
	$(BUILD_DIR)/telemetry_gw

.PHONY: all clean

all: $(TARGETS)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(COMMON_OBJ): $(COMMON_SRC) qnx/common/rt_utils.h qnx/include/safereflex.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/sensor_rm: qnx/sensor_rm/main.c $(COMMON_OBJ) qnx/include/safereflex.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< $(COMMON_OBJ) $(LDFLAGS) -o $@

$(BUILD_DIR)/actuator_rm: qnx/actuator_rm/main.c $(COMMON_OBJ) qnx/include/safereflex.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< $(COMMON_OBJ) $(LDFLAGS) -o $@

$(BUILD_DIR)/reflex_core: qnx/reflex_core/main.c $(COMMON_OBJ) qnx/include/safereflex.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< $(COMMON_OBJ) $(LDFLAGS) -o $@

$(BUILD_DIR)/ai_planner: qnx/ai_planner/main.c $(COMMON_OBJ) qnx/include/safereflex.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< $(COMMON_OBJ) $(LDFLAGS) -o $@

$(BUILD_DIR)/ha_guardian: qnx/ha_guardian/main.c $(COMMON_OBJ) qnx/include/safereflex.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< $(COMMON_OBJ) $(LDFLAGS) -o $@

$(BUILD_DIR)/telemetry_gw: qnx/telemetry_gw/main.c $(COMMON_OBJ) qnx/include/safereflex.h | $(BUILD_DIR)
	$(CC) $(CFLAGS) $< $(COMMON_OBJ) $(SOCKLIB) -o $@

clean:
	rm -rf build
