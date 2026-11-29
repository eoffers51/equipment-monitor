# blackbox: hardware-free event log on a caller-supplied buffer (ADR-002, T13). Only standard C headers,
# so no REQUIRES: the RTC buffer comes from board_hal (hal_rtcmem) through main/.
idf_component_register(SRCS "blackbox.c"
                       INCLUDE_DIRS "include")
