# mpu6050: register-level driver for the MPU-6050 accelerometer on the GY-521 (T06, ADR-006).
# It reaches the chip only through board_hal (hal_i2c.h for the bus, hal_time.h for the 100 ms
# wait after a reset).
#
# REQUIRES (public): board_hal, because hal_i2c_dev_t is a parameter of every function in
# include/mpu6050.h, so every caller needs that header too.
# No PRIV_REQUIRES: hal_time.h, used only inside mpu6050.c, also comes from board_hal.
idf_component_register(SRCS "mpu6050.c"
                       INCLUDE_DIRS "include"
                       REQUIRES board_hal)
