/* SPDX-License-Identifier: LicenseRef-Proprietary
 * Author: Codex
 * Build-time board identity and parameter differences only.
 * Shared control logic and persisted-data layouts must not depend on the model.
 */
#ifndef BC_PRODUCT_CONFIG_H
#define BC_PRODUCT_CONFIG_H

#ifndef BC_PRODUCT_MODEL
#error "Select BC_PRODUCT_MODEL=1200 or 1500 in the build target."
#elif (BC_PRODUCT_MODEL == 1200)
#define BC_PRODUCT_NAME                 "WG-BC1200M"
#define BC_PRODUCT_NAME_DIGIT           '2'
#define BC_CTRL_INDUCTANCE_H            5.8e-6f
#define BC_CTRL_CAPACITANCE_F           4 * 680e-6f
#define BC_L_LOOP_CUTOFF_HZ             2500.0f
#define BC_L_LOOP_SIN                   (0.939692621f)
#define BC_L_LOOP_TAN                   (2.747477419f)
#define BC_V_LOOP_CUTOFF_HZ             250.0f
#define BC_LED_MODE_DEFAULT             1
#define BC_HAS_CHG_DSG                  1
#define BC_HAS_FAN                      1
#define BC_HAS_LED2_LED3                0
#define BC_LG_PORT                      GPIO_PORT_C
#define BC_LG_PIN                       13
#define BC_LR_PORT                      GPIO_PORT_F
#define BC_LR_PIN                       02
#define BC_BAT_CURR_MAX                 80.00f
#define BC_BAT_POWER                    1200
#define BC_BAT_12V_CURR_DEFAULT         80.00f
#define BC_BAT_16V_CURR_DEFAULT         65.00f
#define BC_BAT_24V_CURR_DEFAULT         40.00f
#define BC_BAT_36V_CURR_DEFAULT         27.00f
#define BC_BAT_48V_CURR_DEFAULT         20.00f
#define BC_BASIC_CURR_MAX               85.00f
#define BC_BASIC_CURR_DEFAULT           80.00f
#define BC_BASIC_POWER_MAX              3000
#define BC_BASIC_POWER_DEFAULT          1200
#define BC_STANDARD_12V_CURR_MAX        85.00f
#define BC_STANDARD_12V_CURR_DEFAULT    82.00f
#define BC_STANDARD_16V_CURR_MAX        80.00f
#define BC_STANDARD_16V_CURR_DEFAULT    77.00f
#define BC_STANDARD_24V_CURR_MAX        55.00f
#define BC_STANDARD_24V_CURR_DEFAULT    52.00f
#define BC_STANDARD_36V_CURR_MAX        38.00f
#define BC_STANDARD_36V_CURR_DEFAULT    35.00f
#define BC_STANDARD_48V_CURR_MAX        30.00f
#define BC_STANDARD_48V_CURR_DEFAULT    27.00f
#define BC_STANDARD_POWER              1200
#define BC_STANDARD_A_POWER_DEFAULT    1300U
#define BC_FACTORY_INP_POWER_DEFAULT   1300.0f
#define BC_PARAM_CURR_MAX_RAW           8500
#define BC_PARAM_POWER_MAX              1200
#define BC_MPPT_CURR_DEFAULT            80.00f
#define BC_MPPT_CURR_MAX                85.00f
#define BC_MPPT_CURR_DEFAULT_RAW        8000U
#define BC_MPPT_CURR_MAX_RAW            8500U
#define BC_MPPT_POWER_DEFAULT           2000U
#define BC_MPPT_POWER_MAX               2500U
#elif (BC_PRODUCT_MODEL == 1500)
#define BC_PRODUCT_NAME                 "WG-BC1500M"
#define BC_PRODUCT_NAME_DIGIT           '5'
#define BC_CTRL_INDUCTANCE_H            3.3e-6f
#define BC_CTRL_CAPACITANCE_F           12 * 470e-6f
#define BC_L_LOOP_CUTOFF_HZ             2000.0f
#define BC_L_LOOP_SIN                   (0.707106781f)
#define BC_L_LOOP_TAN                   (1.0f)
#define BC_V_LOOP_CUTOFF_HZ             350.0f
#define BC_LED_MODE_DEFAULT             1
#define BC_HAS_CHG_DSG                  0
#define BC_HAS_FAN                      0
#define BC_HAS_LED2_LED3                1
#define BC_LG_PORT                      GPIO_PORT_C
#define BC_LG_PIN                       08
#define BC_LR_PORT                      GPIO_PORT_C
#define BC_LR_PIN                       09
#define BC_BAT_CURR_MAX                 100.00f
#define BC_BAT_POWER                    1500
#define BC_BAT_12V_CURR_DEFAULT         100.00f
#define BC_BAT_16V_CURR_DEFAULT         80.00f
#define BC_BAT_24V_CURR_DEFAULT         50.00f
#define BC_BAT_36V_CURR_DEFAULT         35.00f
#define BC_BAT_48V_CURR_DEFAULT         25.00f
#define BC_BASIC_CURR_MAX               125.00f
#define BC_BASIC_CURR_DEFAULT           100.00f
#define BC_BASIC_POWER_MAX              6000
#define BC_BASIC_POWER_DEFAULT          1500
#define BC_STANDARD_12V_CURR_MAX        105.00f
#define BC_STANDARD_12V_CURR_DEFAULT    102.00f
#define BC_STANDARD_16V_CURR_MAX        95.00f
#define BC_STANDARD_16V_CURR_DEFAULT    92.00f
#define BC_STANDARD_24V_CURR_MAX        65.00f
#define BC_STANDARD_24V_CURR_DEFAULT    62.00f
#define BC_STANDARD_36V_CURR_MAX        45.00f
#define BC_STANDARD_36V_CURR_DEFAULT    42.00f
#define BC_STANDARD_48V_CURR_MAX        35.00f
#define BC_STANDARD_48V_CURR_DEFAULT    32.00f
#define BC_STANDARD_POWER              1500
#define BC_STANDARD_A_POWER_DEFAULT    1500U
#define BC_FACTORY_INP_POWER_DEFAULT   1500.0f
#define BC_PARAM_CURR_MAX_RAW           12500
#define BC_PARAM_POWER_MAX              1500
#define BC_MPPT_CURR_DEFAULT            100.00f
#define BC_MPPT_CURR_MAX                100.00f
#define BC_MPPT_CURR_DEFAULT_RAW        10000U
#define BC_MPPT_CURR_MAX_RAW            10000U
#define BC_MPPT_POWER_DEFAULT           2500U
#define BC_MPPT_POWER_MAX               3000U
#else
#error "Unsupported BC_PRODUCT_MODEL."
#endif

/* Keep the existing independent LED(1)/MOS(0) build override. */
#ifndef LED_ON_OFF
#define LED_ON_OFF BC_LED_MODE_DEFAULT
#endif
#if (LED_ON_OFF != 0) && (LED_ON_OFF != 1)
#error "LED_ON_OFF must be 0 (MOS) or 1 (LED)."
#endif

#endif /* BC_PRODUCT_CONFIG_H */
