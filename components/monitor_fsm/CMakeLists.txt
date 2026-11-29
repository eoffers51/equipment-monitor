# monitor_fsm: hardware-free device FSM (docs/fsm.md, T11 header, T12 table). No REQUIRES:
# plain C11, nothing from ESP-IDF, so the host tests build it with gcc (ADR-006).
idf_component_register(SRCS "monitor_fsm.c"
                       INCLUDE_DIRS "include")
