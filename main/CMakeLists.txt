# main: the application only (init + wiring). It reaches the chip through board_hal and the
# sensor drivers (bmp280, mpu6050). bmp280 brings bmp280_calc along (its REQUIRES), so it is not listed here.
# freertos and log are common requirements of every component, so they are not listed.
# No INCLUDE_DIRS: quoted includes already find board_pins.h / app_config.h in this folder,
# and nothing may ever require main, so main exports no headers.
idf_component_register(SRCS "main.c" "sampler_task.c" "control_task.c" "buttons.c"
                       PRIV_REQUIRES board_hal analysis blackbox bmp280 button_decoder indicator monitor_fsm mpu6050
                       LDFRAGMENTS "linker.lf")
