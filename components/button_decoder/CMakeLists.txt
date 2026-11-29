# button_decoder: hardware-free logic (T10, ADR-005): two raw button levels per 1 ms tick -> events.
# No REQUIRES / PRIV_REQUIRES: plain C11, nothing from ESP-IDF, so the host tests build it with gcc.
# linker.lf only places the code in IRAM (it runs in the tick ISR); the C source stays hardware-free.
idf_component_register(SRCS "button_decoder.c"
                       INCLUDE_DIRS "include"
                       LDFRAGMENTS "linker.lf")
