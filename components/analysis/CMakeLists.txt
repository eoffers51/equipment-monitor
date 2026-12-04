# analysis: hardware-free logic (RMS, thresholds, hysteresis, qualification, ambient baseline), T08-T09, T18.
# No REQUIRES / PRIV_REQUIRES: it must compile with plain C11, so it asks for nothing from ESP-IDF.
idf_component_register(SRCS "ambient.c" "analysis.c" "threshold.c"
                       INCLUDE_DIRS "include")
