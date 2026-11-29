# indicator: hardware-free LED patterns (docs/fsm.md LED table, T11 header, T12 code).
# REQUIRES monitor_fsm only for fsm_state_t (public: indicator.h includes monitor_fsm.h).
idf_component_register(SRCS "indicator.c"
                       INCLUDE_DIRS "include"
                       REQUIRES monitor_fsm)
