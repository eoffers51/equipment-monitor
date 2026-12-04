#include "unity.h"

// Each test file has a function that runs its tests
void run_bmp280_calc_tests(void);
void run_analysis_tests(void);
void run_threshold_tests(void);
void run_ambient_tests(void);
void run_button_decoder_tests(void);
void run_monitor_fsm_tests(void);
void run_indicator_tests(void);
void run_blackbox_tests(void);

// Unity calls these before and after every test (nothing to do here)
void setUp(void)
{
}
void tearDown(void)
{
}

int main(void)
{
    UNITY_BEGIN();
    run_bmp280_calc_tests();
    run_analysis_tests();
    run_threshold_tests();
    run_ambient_tests();
    run_button_decoder_tests();
    run_monitor_fsm_tests();
    run_indicator_tests();
    run_blackbox_tests();
    return UNITY_END(); // number of failed tests: 0 = all passed
}
