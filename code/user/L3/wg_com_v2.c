#include "product_config.h"
#include "wg_com_v2.h"
#include "bsp_usart.h"
#include "section.h"
#include "stdint.h"
#include "string.h"
#include <stdarg.h>
#include "stdio.h"
#include "bsp_dma.h"
#include "get_com_data.h"
#include "eeprom_cfg.h"
#include "fault.h"
#include "bat_mode.h"
#include "basic_mode.h"
#include "parallel_mode.h"

extern uint32_t systemtime;

static uint8_t host_addr = WG_COM_V2_HOST_ADDR;
static usart_output_port_t wg_com_v2_active_port = OUTPUT_USART0;
static uint8_t wg_com_v2_is_accepted_addr(usart_output_port_t port, uint8_t rx_addr);

static uint8_t wg_com_tx_buffer[WG_COM_V2_BUFFER_SIZE];
static uint32_t wg_com_tx_buffer_cnt = 0;

#if (APP_EEPROM_CLEAR_RS485_FEATURES == 1)
#define WG_COM_V2_EEPROM_CLEAR_ADDR        (0x0410U)
#define WG_COM_V2_EEPROM_CLEAR_COUNT       (2U)
#define WG_COM_V2_EEPROM_CLEAR_MAGIC       (0xC1EAU)
#define WG_COM_V2_EEPROM_CLEAR_SETTINGS    (1U)
#define WG_COM_V2_EEPROM_CLEAR_CALIBRATION (2U)
#endif

#if (APP_PARALLEL_RS485_FEATURES == 1)
static uint8_t wg_com_v2_parallel_broadcast_reply_pending = 0U;
static uint8_t wg_com_v2_parallel_broadcast_reply_buffer[WG_COM_V2_BUFFER_SIZE];
static uint16_t wg_com_v2_parallel_broadcast_reply_len = 0U;
static uint32_t wg_com_v2_parallel_broadcast_reply_due_ms = 0UL;
#endif

static uint8_t wg_com_rx_buffer[WG_COM_V2_BUFFER_SIZE];
static uint32_t wg_com_rx_buffer_cnt = 0;
static uint8_t wg_com_usart2_rx_buffer[WG_COM_V2_BUFFER_SIZE];
static uint32_t wg_com_usart2_rx_buffer_cnt = 0;
static uint8_t wg_com_usart0_rx_buffer[WG_COM_V2_BUFFER_SIZE];
static uint32_t wg_com_usart0_rx_buffer_cnt = 0;

wg_com_v2_product_info_t wg_com_v2_product_info;
wg_com_v2_realtime_data_t wg_com_v2_realtime_data;
wg_com_v2_ctrl_t wg_com_v2_ctrl;
wg_com_v2_param_t wg_com_v2_param;
usart_dma_bt_buf_t usart_dma_bt_buf;

#define BT_DBG_STAGE_TRIGGER   1U
#define BT_DBG_STAGE_QUERY_TX  2U
#define BT_DBG_STAGE_QUERY_RX  3U
#define BT_DBG_STAGE_NAME_TX   4U
#define BT_DBG_STAGE_NAME_RX   5U
#define BT_DBG_STAGE_ERROR     6U
#define BT_DBG(stage, result, value) app_debug_event_push(APP_DBG_EVT_BT_NAME, APP_DBG_AREA_BT, (stage), usart_dma_bt_buf.rx_step, usart_dma_bt_buf.buffer_size, (result), (value))

static uint8_t wg_com_v2_is_modbus_cmd(uint8_t cmd)
{
    return ((cmd == WG_COM_V2_CMD_READ) ||
            (cmd == WG_COM_V2_CMD_WRITE_DATA) ||
            (cmd == WG_COM_V2_CMD_WRITE_STR)) ? 1U : 0U;
}

static void wg_com_v2_bt_cancel_name_session(void)
{
    if((usart_dma_bt_buf.rx_step == 1U) ||
       (usart_dma_bt_buf.rx_step == 3U) ||
       (usart_dma_bt_buf.rx_step == 0xffU))
    {
        BT_DBG(BT_DBG_STAGE_ERROR, APP_DBG_RESULT_FAIL, usart_dma_bt_buf.rx_step);
        usart_dma_bt_buf.rx_step = 0U;
        usart_dma_bt_buf.rx_data_step = 0U;
        usart_dma_bt_buf.buffer_size = 0U;
        memset((uint8_t*)usart_dma_bt_buf.usart_buf, 0, sizeof(usart_dma_bt_buf.usart_buf));
    }
}
static CM_USART_TypeDef *wg_com_v2_get_usart_unit(usart_output_port_t port)
{
    if(port == OUTPUT_USART2)
    {
        return CM_USART2;
    }

    if(port == OUTPUT_USART0)
    {
        return CM_USART1;
    }

    return NULL;
}

static void wg_com_v2_recover_usart_rx_error(const usart_dma_port_t *port,
                                             uint8_t *rx_buffer,
                                             uint32_t *rx_buffer_cnt)
{
    CM_USART_TypeDef *usart = wg_com_v2_get_usart_unit(port->USARTx);
    uint32_t err_flags = USART_FLAG_FRAME_ERR | USART_FLAG_OVERRUN |
                         USART_FLAG_PARITY_ERR | USART_FLAG_LIN_ERR;

    if((usart == NULL) ||
       (USART_GetStatus(usart, err_flags) == 0U))
    {
        return;
    }

    USART_ClearStatus(usart, err_flags);
    DMA_ChCmd(CM_DMA, port->dma_channel, DISABLE);
    DMA_SetDestAddr(CM_DMA, port->dma_channel, (uint32_t)&port->dma_buffer[0]);
    DMA_SetTransCount(CM_DMA, port->dma_channel, port->buffer_size);
    DMA_ChCmd(CM_DMA, port->dma_channel, ENABLE);
    *(port->rx_cnt) = port->buffer_size;
    *(port->is_rx_flag) = 0U;
    *(port->timeout) = systemtime;
    *rx_buffer_cnt = 0U;
    memset(rx_buffer, 0, WG_COM_V2_BUFFER_SIZE);

    if(port->USARTx == OUTPUT_USART2)
    {
        wg_com_v2_bt_cancel_name_session();
    }
}
static uint8_t mppt_return_state_valid = 0;
static uint16_t mppt_return_power_mode = eSET_BAT_MODE;
static uint16_t mppt_return_bat_mode_fr = 0;
static uint16_t mppt_return_sleep_mode = 0;
static uint16_t mppt_return_charge_mode = eSET_MANUAL_MODE;
static uint16_t mppt_return_boot_time_a = 0;
static uint16_t mppt_return_boot_time_b = 0;
static uint16_t mppt_return_soft_start_a = 0;
static uint16_t mppt_return_soft_start_b = 0;
static uint8_t bat_return_type_valid = 1;
static uint16_t bat_return_type_a = (uint16_t)((eBAT_LA_AGM << 8) | eSYS_12V);
static uint16_t bat_return_type_b = (uint16_t)((eBAT_LI_LFP << 8) | eSYS_24V);
static uint8_t mppt_profile_type_valid = 0;
static uint16_t mppt_profile_type_a = (uint16_t)((eBAT_DCDC << 8) | eSYS_10_60V);
static uint16_t mppt_profile_type_b = (uint16_t)((eBAT_LI_LFP << 8) | eSYS_24V);

static const realtime_data_unit_map_t unit_map[] = {
    {&wg_com_v2_realtime_data.InpVolt, 0.01f},
    {&wg_com_v2_realtime_data.InpCurr, 0.01f},
    {&wg_com_v2_realtime_data.OutVolt, 0.01f},
    {&wg_com_v2_realtime_data.OutCurr, 0.01f},
    {&wg_com_v2_realtime_data.ADDVolt, 0.01f},
    {&wg_com_v2_realtime_data.CompensationVoltA, 0.01f},
    {&wg_com_v2_realtime_data.CompensationVoltB, 0.01f},
    {&wg_com_v2_param.SetInpVolt, 0.01f},
    {&wg_com_v2_param.SetInpCurr, 0.01f},
    {&wg_com_v2_param.SetOutVolt, 0.01f},
    {&wg_com_v2_param.SetOutCurr, 0.01f},
    {&wg_com_v2_param.SetInpUvlo, 0.01f},
    {&wg_com_v2_param.SetInpUvloRecover, 0.01f},
    {&wg_com_v2_param.SetInpOVP, 0.01f},
    {&wg_com_v2_param.SetInpOVPRecover, 0.01f},
    {&wg_com_v2_param.SetOutUvlo, 0.01f},
    {&wg_com_v2_param.SetOutUvloRecover, 0.01f},
    {&wg_com_v2_param.SetOutOVP, 0.01f},
    {&wg_com_v2_param.SetOutOVPRecover, 0.01f},
    {&wg_com_v2_param.SetInpChargLedCurr, 0.01f},
    {&wg_com_v2_param.SetInpFullLedCurr, 0.01f},
    {&wg_com_v2_param.SetOutChargLedCurr, 0.01f},
    {&wg_com_v2_param.SetOutFullLedCurr, 0.01f},
    {&wg_com_v2_param.InpVoltCalibrK, 0.001f},
    {&wg_com_v2_param.InpCurrCalibrK, 0.001f},
    {&wg_com_v2_param.InpShowVoltCalibrK, 0.001f},
    {&wg_com_v2_param.InpShowCurrCalibrK, 0.001f},
    {&wg_com_v2_param.OutVoltCalibrK, 0.001f},
    {&wg_com_v2_param.OutCurrCalibrK, 0.001f},
    {&wg_com_v2_param.OutShowVoltCalibrK, 0.001f},
    {&wg_com_v2_param.OutShowCurrCalibrK, 0.001f},
    {&wg_com_v2_param.AOutShowCurrCalibrK, 0.001f},
    {&wg_com_v2_param.BOutShowCurrCalibrK, 0.001f},
    {&wg_com_v2_param.VoltCompensationAK, 0.001f},   
    {&wg_com_v2_param.VoltCompensationBK, 0.001f},

    {&wg_com_v2_param.AuotForwardOpenVoltA, 0.01f},
    {&wg_com_v2_param.AuotForwardVeerVoltA, 0.01f},
    {&wg_com_v2_param.AuotForwardShutVoltA, 0.01f},
    {&wg_com_v2_param.AuotReverseOpenVoltB, 0.01f},
    {&wg_com_v2_param.AuotReverseShutVoltB, 0.01f},
    {&wg_com_v2_param.SleepExitVoltage, 0.01f},
    {&wg_com_v2_param.SleepExitVoltageHigh, 0.01f},
};

static const wg_com_v2_data_lmt_map_t lmt_map[] = {
    {&wg_com_v2_product_info.Address, 147, 1},
    {&wg_com_v2_product_info.ApplicationScenarios,    4, 0},
    {&wg_com_v2_product_info.BtName,    1, 0},
    {&wg_com_v2_realtime_data.StateCharge,    8, 0},
    {&wg_com_v2_realtime_data.InsideTemp, 150, (uint16_t)(-55)},
    {&wg_com_v2_realtime_data.OutsideTemp,150, (uint16_t)(-55)},
    {&wg_com_v2_realtime_data.PowerMode, 3, 0},
    {&wg_com_v2_realtime_data.ChargMode, 9, 0},
    {&wg_com_v2_realtime_data.Temp2, 150, (uint16_t)(-55)},
    
    {&wg_com_v2_ctrl.FactoryReset, 1, 0},
    {&wg_com_v2_ctrl.PowerOnOff, 1, 0},
    {&wg_com_v2_ctrl.SetPowerMode, 3, 0},
    {&wg_com_v2_ctrl.SetChargMode, 3, 0},
    {&wg_com_v2_ctrl.SetBootTimeA, 180, 0},
    {&wg_com_v2_ctrl.SetBootTimeB, 180, 0},
    {&wg_com_v2_ctrl.SetOnCurrStartTimeA, 180, 0},
    {&wg_com_v2_ctrl.SetOnCurrStartTimeB, 180, 0},
    {&wg_com_v2_ctrl.ZeroCurrCalibration, 1, 0},
    {&wg_com_v2_ctrl.ResetFactoryData, 1, 0},
    {&wg_com_v2_ctrl.BatModeFR, 2, 0},
    {&wg_com_v2_ctrl.MpptSwitch, 1, 0},
    {&wg_com_v2_ctrl.SleepModeOnOff, 1, 0},
    
    {&wg_com_v2_param.InpVoltCalibrK, 1100, 900},
    {&wg_com_v2_param.InpVoltCalibrB, 1100, 900},
    {&wg_com_v2_param.InpCurrCalibrK, 1300, 700},
    {&wg_com_v2_param.InpCurrCalibrB, 1300, 700},
    {&wg_com_v2_param.InpShowVoltCalibrK, 1100, 900},
    {&wg_com_v2_param.InpShowVoltCalibrB, 1100, 900},
    {&wg_com_v2_param.InpShowCurrCalibrK, 1300, 700},
    {&wg_com_v2_param.InpShowCurrCalibrB, 1300, 700},
    {&wg_com_v2_param.OutVoltCalibrK, 1100, 900},
    {&wg_com_v2_param.OutVoltCalibrB, 1100, 900},
    {&wg_com_v2_param.OutCurrCalibrK, 1300, 700},
    {&wg_com_v2_param.OutCurrCalibrB, 1300, 700},
    {&wg_com_v2_param.OutShowVoltCalibrK, 1100, 900},
    {&wg_com_v2_param.OutShowVoltCalibrB, 1100, 900},
    {&wg_com_v2_param.OutShowCurrCalibrK, 1300, 700},
    {&wg_com_v2_param.OutShowCurrCalibrB, 1300, 700},
    {&wg_com_v2_param.AOutShowCurrCalibrK, 1300, 700},
    {&wg_com_v2_param.AOutShowCurrCalibrB, 1300, 700},
    {&wg_com_v2_param.BOutShowCurrCalibrK, 1300, 700},
    {&wg_com_v2_param.BOutShowCurrCalibrB, 1300, 700},
    {&wg_com_v2_param.VoltCompensationAK, 1100, 900},
    {&wg_com_v2_param.VoltCompensationAB, 1100, 900},
    {&wg_com_v2_param.VoltCompensationBK, 1100, 900},
    {&wg_com_v2_param.VoltCompensationBB, 1300, 700},
    {&wg_com_v2_param.SetInpVolt, 6000, 1000},
    {&wg_com_v2_param.SetInpCurr, BC_PARAM_CURR_MAX_RAW, 100},
    {&wg_com_v2_param.SetInpCurrPower, BC_PARAM_POWER_MAX, 50},
    {&wg_com_v2_param.SetOutVolt, 6000, 1000},
    {&wg_com_v2_param.SetOutCurr, BC_PARAM_CURR_MAX_RAW, 100},
    {&wg_com_v2_param.SetOutCurrPower, BC_PARAM_POWER_MAX, 50},
    {&wg_com_v2_param.SetInpUvlo, 6100, 1000},
    {&wg_com_v2_param.SetInpUvloRecover, 6200, 1100},
    {&wg_com_v2_param.SetInpOVP, 6200, 1100},
    {&wg_com_v2_param.SetInpOVPRecover, 6100, 1000},
    {&wg_com_v2_param.SetOutUvlo, 6100, 1000},
    {&wg_com_v2_param.SetOutUvloRecover, 6200, 1100},
    {&wg_com_v2_param.SetOutOVP, 6200, 1100},
    {&wg_com_v2_param.SetOutOVPRecover, 6100, 1000},
    {&wg_com_v2_param.SetInsideTemp, 130, 50},
    {&wg_com_v2_param.SetOutsideTemp,130, 50},
    {&wg_com_v2_param.SetInpChargLedCurr, BC_PARAM_CURR_MAX_RAW, 100},
    {&wg_com_v2_param.SetInpFullLedCurr,  BC_PARAM_CURR_MAX_RAW, 100},
    {&wg_com_v2_param.SetOutChargLedCurr, BC_PARAM_CURR_MAX_RAW, 100},
    {&wg_com_v2_param.SetOutFullLedCurr,  BC_PARAM_CURR_MAX_RAW, 100},
    {&wg_com_v2_param.AuotForwardOpenVoltA, 6000, 100},
    {&wg_com_v2_param.AuotForwardVeerVoltA, 6000, 100},
    {&wg_com_v2_param.AuotForwardShutVoltA, 6000, 100},
    {&wg_com_v2_param.AuotReverseOpenVoltB, 6000, 100},
    {&wg_com_v2_param.AuotReverseShutVoltB, 6000, 100},
    {&wg_com_v2_param.SetTemp2, 115, 50},
    {&wg_com_v2_param.SleepExitVoltage, 6100, 0},
    {&wg_com_v2_param.AgmReverseCcRampMinutes, 300, 1},
    {&wg_com_v2_param.SleepExitVoltageHigh, 6400, 0},
    {&wg_com_v2_param.FastCharge48VEnable, 1, 0},
};

float get_unit_for_addr(void *p)
{
    for (size_t i = 0; i < sizeof(unit_map) / sizeof(unit_map[0]); ++i)
    {
        if (unit_map[i].addr == p)
            return unit_map[i].unit;
    }
    return 1.0f; // default unit 1.0f
}

const wg_com_v2_data_lmt_map_t *get_lmt_for_addr(void *p)
{
    for (size_t i = 0; i < sizeof(lmt_map) / sizeof(lmt_map[0]); ++i)
    {
        if (lmt_map[i].addr == p)
            return &lmt_map[i];
    }
    return NULL;
}

#define STANDARD_MODE_A_POWER_MAX 1500U
#define MPPT_MODE_CURR_MAX_RAW BC_MPPT_CURR_MAX_RAW
#define MPPT_MODE_POWER_MAX BC_MPPT_POWER_MAX
#define FAST_CHARGE_48V_CURR_MAX_RAW 6000U
#define FAST_CHARGE_48V_POWER_MAX 3500U

static uint8_t wg_com_v2_mppt_limits_active(void)
{
    uint16_t power_mode = get_uint16((uint8_t *)&wg_com_v2_ctrl.SetPowerMode);
    uint16_t mppt_switch = get_uint16((uint8_t *)&wg_com_v2_ctrl.MpptSwitch);

    return ((power_mode == eMPPT_MODE) || (mppt_switch != 0U)) ? 1U : 0U;
}
static uint8_t wg_com_v2_fast_charge_48v_active(uint16_t bat_type)
{
    uint16_t power_mode = get_uint16((uint8_t *)&wg_com_v2_ctrl.SetPowerMode);
    uint16_t enabled = get_uint16((uint8_t *)&wg_com_v2_param.FastCharge48VEnable);

    return ((power_mode == eSET_BAT_MODE) &&
            (enabled != 0U) &&
            ((bat_type & 0x00FFU) == eSYS_48V)) ? 1U : 0U;
}

static uint16_t get_dynamic_up_lmt_for_addr(void *p, const wg_com_v2_data_lmt_map_t *lmt)
{
    uint16_t power_mode = get_uint16((uint8_t *)&wg_com_v2_ctrl.SetPowerMode);
    uint16_t bat_type_a = get_uint16((uint8_t *)&wg_com_v2_ctrl.InpBatyType);
    uint16_t bat_type_b = get_uint16((uint8_t *)&wg_com_v2_ctrl.OutBatyType);
    uint16_t inp_uvlo = get_uint16((uint8_t *)&wg_com_v2_param.SetInpUvlo);
    uint32_t high_max_wide = (uint32_t)inp_uvlo + 300UL;

    if(p == (void *)&wg_com_v2_param.SleepExitVoltage)
    {
        return (inp_uvlo > 100U) ? (uint16_t)(inp_uvlo - 100U) : 0U;
    }
    if(p == (void *)&wg_com_v2_param.SleepExitVoltageHigh)
    {
        return (high_max_wide > 65535UL) ? 65535U : (uint16_t)high_max_wide;
    }

    if((p == (void *)&wg_com_v2_param.SetInpCurr) &&
       (wg_com_v2_fast_charge_48v_active(bat_type_a) != 0U))
    {
        return FAST_CHARGE_48V_CURR_MAX_RAW;
    }
    if((p == (void *)&wg_com_v2_param.SetOutCurr) &&
       (wg_com_v2_fast_charge_48v_active(bat_type_b) != 0U))
    {
        return FAST_CHARGE_48V_CURR_MAX_RAW;
    }
    if((p == (void *)&wg_com_v2_param.SetInpCurrPower) &&
       (wg_com_v2_fast_charge_48v_active(bat_type_a) != 0U))
    {
        return FAST_CHARGE_48V_POWER_MAX;
    }
    if((p == (void *)&wg_com_v2_param.SetOutCurrPower) &&
       (wg_com_v2_fast_charge_48v_active(bat_type_b) != 0U))
    {
        return FAST_CHARGE_48V_POWER_MAX;
    }

    if((p == (void *)&wg_com_v2_param.SetInpCurrPower) &&
       (power_mode == eSET_STANDARD_MODE))
    {
        return STANDARD_MODE_A_POWER_MAX;
    }

    if(((p == (void *)&wg_com_v2_param.SetInpCurr) ||
        (p == (void *)&wg_com_v2_param.SetOutCurr)) &&
       (wg_com_v2_mppt_limits_active() != 0U))
    {
        return MPPT_MODE_CURR_MAX_RAW;
    }

    if(((p == (void *)&wg_com_v2_param.SetInpCurrPower) ||
        (p == (void *)&wg_com_v2_param.SetOutCurrPower)) &&
       (wg_com_v2_mppt_limits_active() != 0U))
    {
        return MPPT_MODE_POWER_MAX;
    }

    if(((p == (void *)&wg_com_v2_param.SetInpCurrPower) ||
        (p == (void *)&wg_com_v2_param.SetOutCurrPower)) &&
       (power_mode == eSET_CUSTOM_MODE))
    {
        return BASIC_BAT_SYS_12V_MAX_POWER_VOLT;
    }

    return lmt->up_lmt;
}

static uint16_t wg_com_v2_mppt_return_charge_mode(uint16_t charge_mode)
{
    if((charge_mode == eSET_AUTO_MODE) || (charge_mode == eSET_MANUAL_MODE))
    {
        return charge_mode;
    }

    return eSET_MANUAL_MODE;
}

static void wg_com_v2_note_non_mppt_control_state_snapshot(uint16_t power_mode,
                                                          uint16_t bat_mode_fr,
                                                          uint16_t sleep_mode,
                                                          uint16_t bat_type_a,
                                                          uint16_t bat_type_b,
                                                          uint16_t charge_mode,
                                                          uint16_t boot_time_a,
                                                          uint16_t boot_time_b,
                                                          uint16_t soft_start_a,
                                                          uint16_t soft_start_b)
{
    mppt_return_power_mode = power_mode;
    mppt_return_bat_mode_fr = bat_mode_fr;
    mppt_return_sleep_mode = (power_mode == eSET_BAT_MODE) ? sleep_mode : 0;
    if(power_mode == eSET_BAT_MODE)
    {
        bat_return_type_a = bat_type_a;
        bat_return_type_b = bat_type_b;
        bat_return_type_valid = 1U;
        eeprom_save_mppt_return_battery_types(bat_return_type_a, bat_return_type_b);
        mppt_return_charge_mode = wg_com_v2_mppt_return_charge_mode(charge_mode);
        mppt_return_boot_time_a = boot_time_a;
        mppt_return_boot_time_b = boot_time_b;
        mppt_return_soft_start_a = soft_start_a;
        mppt_return_soft_start_b = soft_start_b;
    }
    else
    {
        mppt_return_charge_mode = eSET_MANUAL_MODE;
        mppt_return_boot_time_a = 0;
        mppt_return_boot_time_b = 0;
        mppt_return_soft_start_a = 0;
        mppt_return_soft_start_b = 0;
    }
    mppt_return_state_valid = 1;
}

static void wg_com_v2_note_non_mppt_control_state_with_sleep(uint16_t power_mode,
                                                            uint16_t bat_mode_fr,
                                                            uint16_t sleep_mode)
{
    uint16_t bat_type_a = 0;
    uint16_t bat_type_b = 0;
    uint16_t charge_mode = 0;
    uint16_t boot_time_a = 0;
    uint16_t boot_time_b = 0;
    uint16_t soft_start_a = 0;
    uint16_t soft_start_b = 0;

    WG_COM_V2_GET_DATA_UINT(bat_type_a, wg_com_v2_ctrl.InpBatyType);
    WG_COM_V2_GET_DATA_UINT(bat_type_b, wg_com_v2_ctrl.OutBatyType);
    WG_COM_V2_GET_DATA_UINT(charge_mode, wg_com_v2_ctrl.SetChargMode);
    WG_COM_V2_GET_DATA_UINT(boot_time_a, wg_com_v2_ctrl.SetBootTimeA);
    WG_COM_V2_GET_DATA_UINT(boot_time_b, wg_com_v2_ctrl.SetBootTimeB);
    WG_COM_V2_GET_DATA_UINT(soft_start_a, wg_com_v2_ctrl.SetOnCurrStartTimeA);
    WG_COM_V2_GET_DATA_UINT(soft_start_b, wg_com_v2_ctrl.SetOnCurrStartTimeB);
    wg_com_v2_note_non_mppt_control_state_snapshot(power_mode,
                                                   bat_mode_fr,
                                                   sleep_mode,
                                                   bat_type_a,
                                                   bat_type_b,
                                                   charge_mode,
                                                   boot_time_a,
                                                   boot_time_b,
                                                   soft_start_a,
                                                   soft_start_b);
}
static void wg_com_v2_note_mppt_profile_type(uint16_t bat_type_a, uint16_t bat_type_b)
{
    mppt_profile_type_a = bat_type_a;
    mppt_profile_type_b = bat_type_b;
    mppt_profile_type_valid = 1U;
}

static void wg_com_v2_restore_mppt_profile_type(void)
{
    if(mppt_profile_type_valid == 0U)
    {
        return;
    }

    WG_COM_V2_SET_DATA_UINT(mppt_profile_type_a, wg_com_v2_ctrl.InpBatyType);
    WG_COM_V2_SET_DATA_UINT(mppt_profile_type_b, wg_com_v2_ctrl.OutBatyType);
}

void wg_com_v2_note_non_mppt_control_state(uint16_t power_mode, uint16_t bat_mode_fr)
{
    uint16_t sleep_mode = 0;

    WG_COM_V2_GET_DATA_UINT(sleep_mode, wg_com_v2_ctrl.SleepModeOnOff);
    wg_com_v2_note_non_mppt_control_state_with_sleep(power_mode, bat_mode_fr, sleep_mode);
}

void wg_com_v2_enter_mppt_control_state(void)
{
    uint16_t power_mode = 0;
    uint16_t bat_mode_fr = 0;

    WG_COM_V2_GET_DATA_UINT(power_mode, wg_com_v2_ctrl.SetPowerMode);
    WG_COM_V2_GET_DATA_UINT(bat_mode_fr, wg_com_v2_ctrl.BatModeFR);

    if(power_mode != eMPPT_MODE)
    {
        wg_com_v2_note_non_mppt_control_state(power_mode, bat_mode_fr);
    }
    WG_COM_V2_SET_DATA_UINT(eMPPT_MODE, wg_com_v2_ctrl.SetPowerMode);
    WG_COM_V2_SET_DATA_UINT(1, wg_com_v2_ctrl.MpptSwitch);
    WG_COM_V2_SET_DATA_UINT(1, wg_com_v2_ctrl.BatModeFR);
    WG_COM_V2_SET_DATA_UINT(0, wg_com_v2_ctrl.SleepModeOnOff);
    fault_clear_alarm(ALARM_AUTOSYS_NO_SYSTEM);
}

void wg_com_v2_exit_mppt_control_state(void)
{
    if(mppt_return_state_valid == 0)
    {
        uint16_t saved_bat_type_a = 0;
        uint16_t saved_bat_type_b = 0;
        uint16_t saved_boot_time_a = 0;
        uint16_t saved_boot_time_b = 0;
        uint16_t saved_soft_start_a = 0;
        uint16_t saved_soft_start_b = 0;

        mppt_return_power_mode = eSET_BAT_MODE;
        mppt_return_bat_mode_fr = 0;
        mppt_return_sleep_mode = 0;
        mppt_return_charge_mode = eSET_MANUAL_MODE;
        mppt_return_boot_time_a = 0;
        mppt_return_boot_time_b = 0;
        mppt_return_soft_start_a = 0;
        mppt_return_soft_start_b = 0;
        if(eeprom_load_mppt_return_battery_state(&saved_bat_type_a,
                                                 &saved_bat_type_b,
                                                 &saved_boot_time_a,
                                                 &saved_boot_time_b,
                                                 &saved_soft_start_a,
                                                 &saved_soft_start_b) != 0U)
        {
            bat_return_type_a = saved_bat_type_a;
            bat_return_type_b = saved_bat_type_b;
            bat_return_type_valid = 1U;
            mppt_return_boot_time_a = saved_boot_time_a;
            mppt_return_boot_time_b = saved_boot_time_b;
            mppt_return_soft_start_a = saved_soft_start_a;
            mppt_return_soft_start_b = saved_soft_start_b;
        }
    }
    WG_COM_V2_SET_DATA_UINT(mppt_return_power_mode, wg_com_v2_ctrl.SetPowerMode);
    WG_COM_V2_SET_DATA_UINT(mppt_return_bat_mode_fr, wg_com_v2_ctrl.BatModeFR);
    WG_COM_V2_SET_DATA_UINT(0, wg_com_v2_ctrl.MpptSwitch);
    WG_COM_V2_SET_DATA_UINT((mppt_return_power_mode == eSET_BAT_MODE) ? mppt_return_sleep_mode : 0,
                            wg_com_v2_ctrl.SleepModeOnOff);
    if(mppt_return_power_mode == eSET_BAT_MODE)
    {
        if(bat_return_type_valid != 0U)
        {
            WG_COM_V2_SET_DATA_UINT(bat_return_type_a, wg_com_v2_ctrl.InpBatyType);
            WG_COM_V2_SET_DATA_UINT(bat_return_type_b, wg_com_v2_ctrl.OutBatyType);
        }
        WG_COM_V2_SET_DATA_UINT(wg_com_v2_mppt_return_charge_mode(mppt_return_charge_mode),
                                wg_com_v2_ctrl.SetChargMode);
        WG_COM_V2_SET_DATA_UINT(mppt_return_boot_time_a, wg_com_v2_ctrl.SetBootTimeA);
        WG_COM_V2_SET_DATA_UINT(mppt_return_boot_time_b, wg_com_v2_ctrl.SetBootTimeB);
        WG_COM_V2_SET_DATA_UINT(mppt_return_soft_start_a, wg_com_v2_ctrl.SetOnCurrStartTimeA);
        WG_COM_V2_SET_DATA_UINT(mppt_return_soft_start_b, wg_com_v2_ctrl.SetOnCurrStartTimeB);
    }
}

static uint8_t wg_com_v2_mode_blocks_mppt(uint16_t power_mode)
{
    return ((power_mode == eSET_STANDARD_MODE) || (power_mode == eSET_CUSTOM_MODE)) ? 1U : 0U;
}

static uint8_t normalize_mode_control_state(uint16_t addr,
                                            uint16_t count,
                                            uint16_t old_power_mode,
                                            uint16_t old_mppt_switch,
                                            uint16_t old_bat_mode_fr,
                                            uint16_t old_sleep_mode,
                                            uint16_t old_bat_type_a,
                                            uint16_t old_bat_type_b,
                                            uint16_t old_charge_mode,
                                            uint16_t old_boot_time_a,
                                            uint16_t old_boot_time_b,
                                            uint16_t old_soft_start_a,
                                            uint16_t old_soft_start_b)
{
    uint8_t changed = 0;
    uint8_t writes_power_mode = (addr <= (WG_COM_V2_CTRL_ADDR + 0x02)) &&
                                ((addr + count) > (WG_COM_V2_CTRL_ADDR + 0x02));
    uint8_t writes_mppt_switch = (addr <= (WG_COM_V2_CTRL_ADDR + 0x0D)) &&
                                 ((addr + count) > (WG_COM_V2_CTRL_ADDR + 0x0D));
    uint16_t power_mode = 0;
    uint16_t mppt_switch = 0;
    uint16_t bat_mode_fr = 0;
    uint16_t sleep_mode = 0;

    (void)old_bat_mode_fr;
    (void)old_sleep_mode;

    WG_COM_V2_GET_DATA_UINT(power_mode, wg_com_v2_ctrl.SetPowerMode);
    WG_COM_V2_GET_DATA_UINT(mppt_switch, wg_com_v2_ctrl.MpptSwitch);
    WG_COM_V2_GET_DATA_UINT(bat_mode_fr, wg_com_v2_ctrl.BatModeFR);
    WG_COM_V2_GET_DATA_UINT(sleep_mode, wg_com_v2_ctrl.SleepModeOnOff);
    if((writes_power_mode != 0U) &&
       (power_mode == eMPPT_MODE) &&
       (wg_com_v2_mode_blocks_mppt(old_power_mode) != 0U))
    {
        WG_COM_V2_SET_DATA_UINT(old_power_mode, wg_com_v2_ctrl.SetPowerMode);
        WG_COM_V2_SET_DATA_UINT(0, wg_com_v2_ctrl.MpptSwitch);
        power_mode = old_power_mode;
        mppt_switch = 0U;
        changed = 1U;
    }
    if((mppt_switch != 0U) &&
       ((wg_com_v2_mode_blocks_mppt(old_power_mode) != 0U) ||
        (wg_com_v2_mode_blocks_mppt(power_mode) != 0U)))
    {
        WG_COM_V2_SET_DATA_UINT(0, wg_com_v2_ctrl.MpptSwitch);
        mppt_switch = 0U;
        changed = 1U;
    }

    if(writes_mppt_switch != 0)
    {
        if(mppt_switch == 1)
        {
            if((old_mppt_switch != 1U) || (old_power_mode != eMPPT_MODE))
            {
                wg_com_v2_note_non_mppt_control_state_snapshot(old_power_mode,
                                                               old_bat_mode_fr,
                                                               old_sleep_mode,
                                                               old_bat_type_a,
                                                               old_bat_type_b,
                                                               old_charge_mode,
                                                               old_boot_time_a,
                                                               old_boot_time_b,
                                                               old_soft_start_a,
                                                               old_soft_start_b);
                wg_com_v2_enter_mppt_control_state();
            }
        }
        else if((old_mppt_switch == 1) || (wg_com_v2_mppt_limits_active() != 0U))
        {
            wg_com_v2_exit_mppt_control_state();
        }
    }
    else if(writes_power_mode != 0)
    {
        if(power_mode == eMPPT_MODE)
        {
            WG_COM_V2_SET_DATA_UINT(1, wg_com_v2_ctrl.MpptSwitch);
            if((old_mppt_switch != 1U) || (old_power_mode != eMPPT_MODE))
            {
                wg_com_v2_note_non_mppt_control_state_snapshot(old_power_mode,
                                                               old_bat_mode_fr,
                                                               old_sleep_mode,
                                                               old_bat_type_a,
                                                               old_bat_type_b,
                                                               old_charge_mode,
                                                               old_boot_time_a,
                                                               old_boot_time_b,
                                                               old_soft_start_a,
                                                               old_soft_start_b);
                wg_com_v2_enter_mppt_control_state();
            }
        }
        else
        {
            uint16_t new_power_mode = power_mode;
            if((old_mppt_switch == 1) || (old_power_mode == eMPPT_MODE))
            {
                wg_com_v2_exit_mppt_control_state();
                WG_COM_V2_SET_DATA_UINT(new_power_mode, wg_com_v2_ctrl.SetPowerMode);
            }
            else
            {
                wg_com_v2_note_non_mppt_control_state(power_mode, bat_mode_fr);
            }
            WG_COM_V2_SET_DATA_UINT(0, wg_com_v2_ctrl.MpptSwitch);
        }
    }

    WG_COM_V2_GET_DATA_UINT(power_mode, wg_com_v2_ctrl.SetPowerMode);
    WG_COM_V2_GET_DATA_UINT(mppt_switch, wg_com_v2_ctrl.MpptSwitch);
    WG_COM_V2_GET_DATA_UINT(bat_mode_fr, wg_com_v2_ctrl.BatModeFR);
    WG_COM_V2_GET_DATA_UINT(sleep_mode, wg_com_v2_ctrl.SleepModeOnOff);
    if(power_mode == eSET_STANDARD_MODE)
    {
        if(bat_mode_fr != 1U)
        {
            WG_COM_V2_SET_DATA_UINT(1, wg_com_v2_ctrl.BatModeFR);
            changed = 1U;
        }
        if(mppt_switch != 0U)
        {
            WG_COM_V2_SET_DATA_UINT(0, wg_com_v2_ctrl.MpptSwitch);
            changed = 1U;
        }
        if(sleep_mode != 0U)
        {
            WG_COM_V2_SET_DATA_UINT(0, wg_com_v2_ctrl.SleepModeOnOff);
            changed = 1U;
        }
    }
    else if(power_mode != eSET_BAT_MODE)
    {
        if(sleep_mode != 0U)
        {
            WG_COM_V2_SET_DATA_UINT(0, wg_com_v2_ctrl.SleepModeOnOff);
            changed = 1U;
        }
    }
    (void)old_boot_time_b;
    (void)old_soft_start_a;
    (void)old_soft_start_b;
    return changed;
}

float wg_com_v2_get_data_uint(float user_data, void *wg_com_v2_data)
{
    uint16_t litend_uint16 = get_uint16((uint8_t *)wg_com_v2_data);
    float unit = get_unit_for_addr(wg_com_v2_data);
    const wg_com_v2_data_lmt_map_t *lmt_map = get_lmt_for_addr(wg_com_v2_data);

    if ((uint16_t)(user_data / unit) != litend_uint16)
    {
        if (lmt_map != NULL)
        {
            UP_DN_LMT(litend_uint16, get_dynamic_up_lmt_for_addr(wg_com_v2_data, lmt_map), lmt_map->dn_lmt);
            set_uint16((uint8_t *)wg_com_v2_data, litend_uint16);
        }
        user_data = litend_uint16 * unit;
    }

    return user_data;
}

float wg_com_v2_get_data_int(float user_data, void *wg_com_v2_data)
{
    int16_t litend_int16 = get_int16((uint8_t *)wg_com_v2_data);
    float unit = get_unit_for_addr(wg_com_v2_data);
    const wg_com_v2_data_lmt_map_t *lmt_map = get_lmt_for_addr(wg_com_v2_data);

    if ((int16_t)(user_data / unit) != litend_int16)
    {
        if (lmt_map != NULL)
        {
            UP_DN_LMT(litend_int16, (int16_t)get_dynamic_up_lmt_for_addr(wg_com_v2_data, lmt_map), (int16_t)lmt_map->dn_lmt);
            set_int16((uint8_t *)wg_com_v2_data, litend_int16);
        }
        user_data = litend_int16 * unit;
    }

    return user_data;
}

void wg_com_v2_set_data_uint(float user_data, void *wg_com_v2_data)
{
    float unit = get_unit_for_addr(wg_com_v2_data);
    const wg_com_v2_data_lmt_map_t *lmt_map = get_lmt_for_addr(wg_com_v2_data);
    uint16_t act_data_temp = (uint16_t)(user_data / unit + ((unit * 5) / 10.0f));

    if (lmt_map != NULL)
    {
        UP_DN_LMT(act_data_temp, get_dynamic_up_lmt_for_addr(wg_com_v2_data, lmt_map), lmt_map->dn_lmt);
    }

    set_uint16((uint8_t *)wg_com_v2_data, act_data_temp);
}

void wg_com_v2_set_data_int(float user_data, void *wg_com_v2_data)
{
    float unit = get_unit_for_addr(wg_com_v2_data);
    const wg_com_v2_data_lmt_map_t *lmt_map = get_lmt_for_addr(wg_com_v2_data);
    int16_t act_data_temp = (int16_t)user_data / unit;

    if ((int16_t)user_data < 0)
    {
        act_data_temp -= (int16_t)((unit * 5) / 10.0f);
    }
    else
    {
        act_data_temp += (int16_t)((unit * 5) / 10.0f);
    }

    if (lmt_map != NULL)
    {
        UP_DN_LMT(act_data_temp, (int16_t)get_dynamic_up_lmt_for_addr(wg_com_v2_data, lmt_map), (int16_t)lmt_map->dn_lmt);
    }

    set_uint16((uint8_t *)wg_com_v2_data, (uint16_t)act_data_temp);
}

// CRC check calculation
static uint16_t ModBusCRC16(const uint8_t *data, uint16_t length)
{
    uint16_t crc = 0xFFFF; // Initial value of CRC register

    for (uint16_t i = 0; i < length; i++)
    {
        crc ^= data[i];
        for (uint8_t j = 0; j < 8; j++)
        {
            if (crc & 0x0001)
            {
                crc = (crc >> 1) ^ 0xA001; // XOR polynomial
            }
            else
            {
                crc >>= 1;
            }
        }
    }
    return (crc >> 8) | (crc << 8); // Swap bytes for little-endian
}

uint16_t get_uint16(uint8_t *p_data)
{
    return (uint16_t)(p_data[1] | (p_data[0] << 8));
}

int16_t get_int16(uint8_t *p_data)
{
    return (int16_t)(p_data[1] | (p_data[0] << 8));
}

void set_uint16(uint8_t *p_data, uint16_t data)
{
    p_data[0] = (uint8_t)((data >> 8) & 0x00FF);
    p_data[1] = (uint8_t)(data & 0x00FF);
}

void set_int16(uint8_t *p_data, uint16_t data)
{
    p_data[0] = (uint8_t)((data >> 8) & 0x00FF);
    p_data[1] = (uint8_t)(data & 0x00FF);
}

// 地址区域注册
static const addr_region_t addr_regions[] = {
    DEFINE_ADDR_REGION(WG_COM_V2_PRUCUCT_INFO_ADDR, wg_com_v2_product_info),
    DEFINE_ADDR_REGION(WG_COM_V2_REALTIME_DATA_ADDR, wg_com_v2_realtime_data),
    DEFINE_ADDR_REGION(WG_COM_V2_CTRL_ADDR, wg_com_v2_ctrl),
    DEFINE_ADDR_REGION(WG_COM_V2_PARAM_ADDR, wg_com_v2_param)};

// 查找匹配的地址区域
static const addr_region_t *find_addr_region(uint16_t addr, uint16_t count)
{
    for (size_t i = 0; i < sizeof(addr_regions) / sizeof(addr_regions[0]); i++)
    {
        if (addr >= addr_regions[i].start_addr &&
            (addr + count - 1) <= addr_regions[i].end_addr)
        {
            return &addr_regions[i];
        }
    }
    return NULL;
}

// 各区域的具体读写实现
static uint8_t unified_read(uint16_t addr, uint16_t count, uint8_t *data)
{
#if (APP_PARALLEL_RS485_FEATURES == 1)
    if (wg_com_v2_active_port != OUTPUT_USART2)
    {
        if (parallel_mode_read_registers(addr, count, data) != 0U)
        {
            return 1U;
        }
    }
#endif

#if (APP_DEBUG_EVENT_READ_FEATURES == 1)
    if((addr >= WG_COM_V2_APP_DEBUG_ADDR) &&
       ((addr + count) <= (WG_COM_V2_APP_DEBUG_ADDR + WG_COM_V2_APP_DEBUG_REG_COUNT)))
    {
        app_debug_event_read_regs((uint16_t)(addr - WG_COM_V2_APP_DEBUG_ADDR), count, data);
        return 1;
    }

#endif

    const addr_region_t *region = find_addr_region(addr, count);
    if (region == NULL)
        return 0;

    uint16_t offset = addr - region->start_addr;
    memcpy(data, (uint8_t *)region->data_ptr + offset * 2, count * 2);
    return 1;
}


#if (APP_EEPROM_CLEAR_RS485_FEATURES == 1)
static uint16_t wg_com_v2_payload_get_u16(const uint8_t *data)
{
    return (uint16_t)(((uint16_t)data[0] << 8U) | (uint16_t)data[1]);
}

static uint8_t wg_com_v2_handle_eeprom_clear_write(uint16_t addr, uint16_t count, const uint8_t *data)
{
    uint16_t magic;
    uint16_t action;

    if((addr != WG_COM_V2_EEPROM_CLEAR_ADDR) || (count != WG_COM_V2_EEPROM_CLEAR_COUNT) || (data == NULL))
    {
        return 0U;
    }
    if(wg_com_v2_active_port != OUTPUT_USART0)
    {
        return 0U;
    }

    magic = wg_com_v2_payload_get_u16(&data[0]);
    action = wg_com_v2_payload_get_u16(&data[2]);
    if(magic != WG_COM_V2_EEPROM_CLEAR_MAGIC)
    {
        return 0U;
    }
    if(action == WG_COM_V2_EEPROM_CLEAR_SETTINGS)
    {
        return eeprom_clear_settings_to_app_defaults();
    }
    if(action == WG_COM_V2_EEPROM_CLEAR_CALIBRATION)
    {
        return eeprom_clear_calibration_to_app_defaults();
    }
    return 0U;
}
#endif

static uint8_t wg_com_v2_is_p03_user_range(uint16_t addr, uint16_t count)
{
    uint32_t write_start = (uint32_t)addr;
    uint32_t write_end = write_start + (uint32_t)count;
    uint32_t user_start = (uint32_t)WG_COM_V2_PARAM_ADDR + ((uint32_t)EEPROM_PARAM_CAL_SIZE / 2UL);
    uint32_t user_end = user_start + ((uint32_t)EEPROM_PARAM_USER_SIZE / 2UL);

    return ((write_start < user_end) && (write_end > user_start)) ? 1U : 0U;
}

static uint8_t wg_com_v2_is_p03_curr_power_field(const void *addr)
{
    return ((addr == (const void *)&wg_com_v2_param.SetInpCurr) ||
            (addr == (const void *)&wg_com_v2_param.SetInpCurrPower) ||
            (addr == (const void *)&wg_com_v2_param.SetOutCurr) ||
            (addr == (const void *)&wg_com_v2_param.SetOutCurrPower)) ? 1U : 0U;
}

static void wg_com_v2_force_lmt_uint_for_save(void *addr)
{
    const wg_com_v2_data_lmt_map_t *map = get_lmt_for_addr(addr);
    uint16_t raw_data = get_uint16((uint8_t *)addr);

    if(map != NULL)
    {
        UP_DN_LMT(raw_data, get_dynamic_up_lmt_for_addr(addr, map), map->dn_lmt);
        set_uint16((uint8_t *)addr, raw_data);
    }
}

static void wg_com_v2_normalize_sleep_exit_thresholds(void)
{
    uint16_t inp_uvlo = get_uint16((uint8_t *)&wg_com_v2_param.SetInpUvlo);
    uint16_t low = get_uint16((uint8_t *)&wg_com_v2_param.SleepExitVoltage);
    uint16_t high = get_uint16((uint8_t *)&wg_com_v2_param.SleepExitVoltageHigh);
    uint16_t low_max = (inp_uvlo > 100U) ? (uint16_t)(inp_uvlo - 100U) : 0U;
    uint16_t high_min = (inp_uvlo > 300U) ? (uint16_t)(inp_uvlo - 300U) : 0U;
    uint32_t high_max_wide = (uint32_t)inp_uvlo + 300UL;
    uint16_t high_max = (high_max_wide > 65535UL) ? 65535U : (uint16_t)high_max_wide;

    if(low > low_max)
    {
        low = low_max;
    }
    UP_DN_LMT(high, high_max, high_min);
    if(high <= low)
    {
        high = (uint16_t)(low + 1U);
    }

    set_uint16((uint8_t *)&wg_com_v2_param.SleepExitVoltage, low);
    set_uint16((uint8_t *)&wg_com_v2_param.SleepExitVoltageHigh, high);
}

static void wg_com_v2_normalize_p03_user_for_save(uint16_t addr, uint16_t count)
{
    uint32_t write_start = (uint32_t)addr;
    uint32_t write_end = write_start + (uint32_t)count;
    uint32_t user_start = (uint32_t)WG_COM_V2_PARAM_ADDR + ((uint32_t)EEPROM_PARAM_CAL_SIZE / 2UL);
    uint32_t user_end = user_start + ((uint32_t)EEPROM_PARAM_USER_SIZE / 2UL);
    uint32_t field_addr;
    uint32_t byte_offset;
    float data_temp;

    if(wg_com_v2_is_p03_user_range(addr, count) == 0U)
    {
        return;
    }

    for(size_t i = 0U; i < LMT_MAP_SIZE; ++i)
    {
        if(((uint8_t *)lmt_map[i].addr < (uint8_t *)&wg_com_v2_param) ||
           ((uint8_t *)lmt_map[i].addr >= ((uint8_t *)&wg_com_v2_param + sizeof(wg_com_v2_param))))
        {
            continue;
        }

        byte_offset = (uint32_t)((uint8_t *)lmt_map[i].addr - (uint8_t *)&wg_com_v2_param);
        field_addr = (uint32_t)WG_COM_V2_PARAM_ADDR + (byte_offset / 2UL);
        if((field_addr < user_start) || (field_addr >= user_end) ||
           (field_addr < write_start) || (field_addr >= write_end))
        {
            continue;
        }

        data_temp = 0.0f;
        if(wg_com_v2_is_p03_curr_power_field(lmt_map[i].addr) != 0U)
        {
            wg_com_v2_force_lmt_uint_for_save(lmt_map[i].addr);
        }
        else
        {
            (void)wg_com_v2_get_data_uint(data_temp, lmt_map[i].addr);
        }
    }

    wg_com_v2_normalize_sleep_exit_thresholds();
}
static uint8_t unified_write(uint16_t addr, uint16_t count, const uint8_t *data)
{
#if (APP_EEPROM_CLEAR_RS485_FEATURES == 1)
    if(wg_com_v2_handle_eeprom_clear_write(addr, count, data) != 0U)
    {
        return 1U;
    }
#endif

#if (APP_PARALLEL_RS485_FEATURES == 1)
    if (wg_com_v2_active_port != OUTPUT_USART2)
    {
        if (parallel_mode_write_registers(addr, count, data) != 0U)
        {
            return 1U;
        }
    }
#endif

    const addr_region_t *region = find_addr_region(addr, count);
    if (region == NULL)
        return 0;

    uint16_t old_power_mode = 0;
    uint16_t new_power_mode = 0;
    uint16_t old_mppt_switch = 0;
    uint16_t old_bat_mode_fr = 0;
    uint16_t old_sleep_mode = 0;
    uint16_t old_bat_type_a = 0;
    uint16_t old_bat_type_b = 0;
    uint16_t old_charge_mode = 0;
    uint16_t old_boot_time_a = 0;
    uint16_t old_boot_time_b = 0;
    uint16_t new_bat_type_a = 0;
    uint16_t new_bat_type_b = 0;
    uint16_t old_soft_start_a = 0;
    uint16_t old_soft_start_b = 0;
    uint16_t written_boot_time_a = 0;
    uint16_t written_boot_time_b = 0;
    uint16_t written_soft_start_a = 0;
    uint16_t written_soft_start_b = 0;
    uint16_t new_mppt_switch = 0;
    uint8_t writes_power_mode = (addr <= (WG_COM_V2_CTRL_ADDR + 0x02)) &&
                                ((addr + count) > (WG_COM_V2_CTRL_ADDR + 0x02));
    uint8_t writes_mppt_switch = (addr <= (WG_COM_V2_CTRL_ADDR + 0x0D)) &&
                                 ((addr + count) > (WG_COM_V2_CTRL_ADDR + 0x0D));
    uint8_t writes_bat_type_a = (addr <= (WG_COM_V2_CTRL_ADDR + 0x04)) &&
                                ((addr + count) > (WG_COM_V2_CTRL_ADDR + 0x04));
    uint8_t writes_bat_type_b = (addr <= (WG_COM_V2_CTRL_ADDR + 0x05)) &&
                                ((addr + count) > (WG_COM_V2_CTRL_ADDR + 0x05));
    uint8_t writes_bat_type = (writes_bat_type_a != 0U) || (writes_bat_type_b != 0U);
    uint8_t writes_mppt_profile_select = 0;
    uint8_t writes_boot_time_a = (addr <= (WG_COM_V2_CTRL_ADDR + 0x06)) &&
                                 ((addr + count) > (WG_COM_V2_CTRL_ADDR + 0x06));
    uint8_t writes_boot_time_b = (addr <= (WG_COM_V2_CTRL_ADDR + 0x07)) &&
                                 ((addr + count) > (WG_COM_V2_CTRL_ADDR + 0x07));
    uint8_t writes_soft_start_a = (addr <= (WG_COM_V2_CTRL_ADDR + 0x08)) &&
                                  ((addr + count) > (WG_COM_V2_CTRL_ADDR + 0x08));
    uint8_t writes_soft_start_b = (addr <= (WG_COM_V2_CTRL_ADDR + 0x09)) &&
                                  ((addr + count) > (WG_COM_V2_CTRL_ADDR + 0x09));
    uint8_t writes_mppt_timing = (writes_boot_time_a != 0U) ||
                                 (writes_boot_time_b != 0U) ||
                                 (writes_soft_start_a != 0U) ||
                                 (writes_soft_start_b != 0U);
    uint8_t power_mode_changed = 0;
    uint8_t mppt_switch_changed = 0;
    uint8_t bat_type_changed = 0;
    uint8_t boot_time_a_changed = 0;
    uint8_t boot_time_b_changed = 0;
    uint8_t soft_start_a_changed = 0;
    uint8_t soft_start_b_changed = 0;
    uint16_t offset = addr - region->start_addr;

    WG_COM_V2_GET_DATA_UINT(old_power_mode, wg_com_v2_ctrl.SetPowerMode);
    WG_COM_V2_GET_DATA_UINT(old_mppt_switch, wg_com_v2_ctrl.MpptSwitch);
    WG_COM_V2_GET_DATA_UINT(old_bat_mode_fr, wg_com_v2_ctrl.BatModeFR);
    WG_COM_V2_GET_DATA_UINT(old_sleep_mode, wg_com_v2_ctrl.SleepModeOnOff);
    WG_COM_V2_GET_DATA_UINT(old_bat_type_a, wg_com_v2_ctrl.InpBatyType);
    WG_COM_V2_GET_DATA_UINT(old_bat_type_b, wg_com_v2_ctrl.OutBatyType);
    WG_COM_V2_GET_DATA_UINT(old_charge_mode, wg_com_v2_ctrl.SetChargMode);
    WG_COM_V2_GET_DATA_UINT(old_boot_time_a, wg_com_v2_ctrl.SetBootTimeA);
    WG_COM_V2_GET_DATA_UINT(old_boot_time_b, wg_com_v2_ctrl.SetBootTimeB);
    WG_COM_V2_GET_DATA_UINT(old_soft_start_a, wg_com_v2_ctrl.SetOnCurrStartTimeA);
    WG_COM_V2_GET_DATA_UINT(old_soft_start_b, wg_com_v2_ctrl.SetOnCurrStartTimeB);

    if(((writes_power_mode != 0) || (writes_mppt_switch != 0) || (writes_bat_type != 0)) &&
       (old_power_mode == eSET_BAT_MODE))
    {
        if(!eeprom_save_battery_mode_profiles())
        {
            return 0;
        }
    }
    else if(((writes_power_mode != 0) || (writes_mppt_switch != 0) || (writes_bat_type != 0)) &&
            ((old_power_mode == eMPPT_MODE) || (old_mppt_switch == 1U)))
    {
        if(!eeprom_save_current_mode_profile())
        {
            return 0;
        }
    }

    if(((writes_power_mode != 0) || (writes_mppt_switch != 0)) && (old_power_mode == eSET_BAT_MODE))
    {
        WG_COM_V2_GET_DATA_UINT(bat_return_type_a, wg_com_v2_ctrl.InpBatyType);
        WG_COM_V2_GET_DATA_UINT(bat_return_type_b, wg_com_v2_ctrl.OutBatyType);
        bat_return_type_valid = 1U;
    }
    if(((writes_power_mode != 0) || (writes_mppt_switch != 0)) &&
       ((old_power_mode == eMPPT_MODE) || (old_mppt_switch == 1U)))
    {
        wg_com_v2_note_mppt_profile_type(old_bat_type_a, old_bat_type_b);
    }

    memcpy((uint8_t *)region->data_ptr + offset * 2, data, count * 2);
    wg_com_v2_normalize_p03_user_for_save(addr, count);
    if(writes_mppt_timing != 0U)
    {
        WG_COM_V2_GET_DATA_UINT(written_boot_time_a, wg_com_v2_ctrl.SetBootTimeA);
        WG_COM_V2_GET_DATA_UINT(written_boot_time_b, wg_com_v2_ctrl.SetBootTimeB);
        WG_COM_V2_GET_DATA_UINT(written_soft_start_a, wg_com_v2_ctrl.SetOnCurrStartTimeA);
        WG_COM_V2_GET_DATA_UINT(written_soft_start_b, wg_com_v2_ctrl.SetOnCurrStartTimeB);
        boot_time_a_changed = ((writes_boot_time_a != 0U) &&
                               (old_boot_time_a != written_boot_time_a)) ? 1U : 0U;
        boot_time_b_changed = ((writes_boot_time_b != 0U) &&
                               (old_boot_time_b != written_boot_time_b)) ? 1U : 0U;
        soft_start_a_changed = ((writes_soft_start_a != 0U) &&
                                (old_soft_start_a != written_soft_start_a)) ? 1U : 0U;
        soft_start_b_changed = ((writes_soft_start_b != 0U) &&
                                (old_soft_start_b != written_soft_start_b)) ? 1U : 0U;
    }
    WG_COM_V2_GET_DATA_UINT(new_power_mode, wg_com_v2_ctrl.SetPowerMode);
    WG_COM_V2_GET_DATA_UINT(new_mppt_switch, wg_com_v2_ctrl.MpptSwitch);
    WG_COM_V2_GET_DATA_UINT(new_bat_type_a, wg_com_v2_ctrl.InpBatyType);
    WG_COM_V2_GET_DATA_UINT(new_bat_type_b, wg_com_v2_ctrl.OutBatyType);
    power_mode_changed = ((writes_power_mode != 0) &&
                          (old_power_mode != new_power_mode)) ? 1U : 0U;
    mppt_switch_changed = ((writes_mppt_switch != 0) &&
                           (old_mppt_switch != new_mppt_switch)) ? 1U : 0U;
    if((old_power_mode == eMPPT_MODE) || (old_mppt_switch == 1U) ||
       (new_power_mode == eMPPT_MODE) || (new_mppt_switch == 1U))
    {
        bat_type_changed = ((writes_bat_type_b != 0U) &&
                            (old_bat_type_b != new_bat_type_b)) ? 1U : 0U;
    }
    else
    {
        bat_type_changed = ((writes_bat_type != 0) &&
                            ((old_bat_type_a != new_bat_type_a) ||
                             (old_bat_type_b != new_bat_type_b))) ? 1U : 0U;
    }
    writes_mppt_profile_select = ((power_mode_changed != 0) ||
                                  (mppt_switch_changed != 0) ||
                                  (bat_type_changed != 0)) ? 1U : 0U;
    if((writes_mppt_timing != 0U) &&
       (power_mode_changed != 0U) &&
       ((new_power_mode == eSET_STANDARD_MODE) ||
        (new_power_mode == eSET_CUSTOM_MODE)))
    {
        note_mode_control_timing_write_update();
    }
    if((writes_power_mode != 0) &&
       (old_power_mode != eSET_BAT_MODE) &&
       (new_power_mode == eSET_BAT_MODE))
    {
        eeprom_note_battery_profile_reload_pending();
    }
    if((addr < (WG_COM_V2_PARAM_ADDR + (sizeof(wg_com_v2_param_t) / 2U))) &&
       ((addr + count) > (WG_COM_V2_PARAM_ADDR + (EEPROM_PARAM_CAL_SIZE / 2U))))
    {
        eeprom_request_current_profile_save();
    }
    if((addr <= (WG_COM_V2_CTRL_ADDR + 0x05)) &&
       ((addr + count) > (WG_COM_V2_CTRL_ADDR + 0x02)))
    {
        request_update_parameter();
    }
    if((addr <= (WG_COM_V2_CTRL_ADDR + 0x09)) &&
       ((addr + count) > (WG_COM_V2_CTRL_ADDR + 0x08)) &&
       ((old_power_mode == eSET_BAT_MODE) ||
        (old_power_mode == eMPPT_MODE) ||
        (old_mppt_switch == 1U) ||
        (new_power_mode == eSET_BAT_MODE) ||
        (new_power_mode == eMPPT_MODE) ||
        (new_mppt_switch == 1U)))
    {
        request_update_parameter();
    }
    if(((addr <= (WG_COM_V2_CTRL_ADDR + 0x02)) &&
        ((addr + count) > (WG_COM_V2_CTRL_ADDR + 0x02))) ||
       ((addr <= (WG_COM_V2_CTRL_ADDR + 0x0E)) &&
        ((addr + count) > (WG_COM_V2_CTRL_ADDR + 0x0C))) ||
       ((addr <= (WG_COM_V2_CTRL_ADDR + 0x09)) &&
        ((addr + count) > (WG_COM_V2_CTRL_ADDR + 0x08))))
    {
        if(normalize_mode_control_state(addr,
                                        count,
                                        old_power_mode,
                                        old_mppt_switch,
                                        old_bat_mode_fr,
                                        old_sleep_mode,
                                        old_bat_type_a,
                                        old_bat_type_b,
                                        old_charge_mode,
                                        old_boot_time_a,
                                        old_boot_time_b,
                                        old_soft_start_a,
                                        old_soft_start_b) != 0)
        {
            request_update_parameter();
        }
    }
    WG_COM_V2_GET_DATA_UINT(new_power_mode, wg_com_v2_ctrl.SetPowerMode);
    WG_COM_V2_GET_DATA_UINT(new_mppt_switch, wg_com_v2_ctrl.MpptSwitch);
    if((writes_mppt_timing != 0U) &&
       (power_mode_changed != 0U) &&
       ((new_power_mode == eSET_STANDARD_MODE) ||
        (new_power_mode == eSET_CUSTOM_MODE)))
    {
        WG_COM_V2_SET_DATA_UINT(written_boot_time_a, wg_com_v2_ctrl.SetBootTimeA);
        WG_COM_V2_SET_DATA_UINT(written_boot_time_b, wg_com_v2_ctrl.SetBootTimeB);
        WG_COM_V2_SET_DATA_UINT(written_soft_start_a, wg_com_v2_ctrl.SetOnCurrStartTimeA);
        WG_COM_V2_SET_DATA_UINT(written_soft_start_b, wg_com_v2_ctrl.SetOnCurrStartTimeB);
    }
    if((new_power_mode == eMPPT_MODE) || (new_mppt_switch == 1U))
    {
        if(((power_mode_changed != 0) || (mppt_switch_changed != 0)) &&
           ((old_power_mode != eMPPT_MODE) && (old_mppt_switch == 0U)) &&
           (mppt_profile_type_valid != 0U))
        {
            wg_com_v2_restore_mppt_profile_type();
            request_update_parameter();
        }
        else if(writes_bat_type != 0)
        {
            WG_COM_V2_GET_DATA_UINT(new_bat_type_a, wg_com_v2_ctrl.InpBatyType);
            WG_COM_V2_GET_DATA_UINT(new_bat_type_b, wg_com_v2_ctrl.OutBatyType);
            wg_com_v2_note_mppt_profile_type(new_bat_type_a, new_bat_type_b);
        }
    }
    WG_COM_V2_GET_DATA_UINT(new_power_mode, wg_com_v2_ctrl.SetPowerMode);
    WG_COM_V2_GET_DATA_UINT(new_mppt_switch, wg_com_v2_ctrl.MpptSwitch);
    if((writes_mppt_timing != 0) &&
       (writes_mppt_profile_select == 0) &&
       ((new_power_mode == eSET_BAT_MODE) ||
        (new_power_mode == eMPPT_MODE) ||
        (new_mppt_switch == 1U)))
    {
        if(!eeprom_save_current_timing_profile())
        {
            return 0;
        }
    }
    if((writes_mppt_profile_select != 0) &&
       ((new_power_mode == eMPPT_MODE) || (new_mppt_switch == 1U)))
    {
        uint16_t mppt_bat_type_a = 0;
        uint16_t mppt_bat_type_b = 0;

        WG_COM_V2_GET_DATA_UINT(mppt_bat_type_a, wg_com_v2_ctrl.InpBatyType);
        WG_COM_V2_GET_DATA_UINT(mppt_bat_type_b, wg_com_v2_ctrl.OutBatyType);
        get_wg_com_v2_data.com_ctrl.SetPowerMode = eMPPT_MODE;
        get_wg_com_v2_data.com_ctrl.BatModeFR = 1U;
        get_wg_com_v2_data.com_ctrl.MpptSwitch = 1U;
        get_wg_com_v2_data.com_ctrl.SleepModeOnOff = 0U;
        get_wg_com_v2_data.com_ctrl.InpBatyType = mppt_bat_type_a;
        get_wg_com_v2_data.com_ctrl.OutBatyType = mppt_bat_type_b;
        wg_com_v2_note_mppt_profile_type(mppt_bat_type_a, mppt_bat_type_b);

        if(eeprom_apply_mppt_mode_profile() == 0U)
        {
            init_mppt_mode_parameter();
            if(!eeprom_save_current_mode_profile())
            {
                return 0;
            }
        }
        if((boot_time_a_changed != 0U) ||
           (boot_time_b_changed != 0U) ||
           (soft_start_a_changed != 0U) ||
           (soft_start_b_changed != 0U))
        {
            if(boot_time_a_changed != 0U)
            {
                WG_COM_V2_SET_DATA_UINT(written_boot_time_a, wg_com_v2_ctrl.SetBootTimeA);
            }
            if(boot_time_b_changed != 0U)
            {
                WG_COM_V2_SET_DATA_UINT(written_boot_time_b, wg_com_v2_ctrl.SetBootTimeB);
            }
            if(soft_start_a_changed != 0U)
            {
                WG_COM_V2_SET_DATA_UINT(written_soft_start_a, wg_com_v2_ctrl.SetOnCurrStartTimeA);
            }
            if(soft_start_b_changed != 0U)
            {
                WG_COM_V2_SET_DATA_UINT(written_soft_start_b, wg_com_v2_ctrl.SetOnCurrStartTimeB);
            }
            if(!eeprom_save_current_timing_profile())
            {
                return 0;
            }
        }
        get_wg_com_data_rum();
        request_update_parameter();
        if(!eeprom_commit_current_pages_for_range((uint16_t)(WG_COM_V2_PARAM_ADDR + (EEPROM_PARAM_CAL_SIZE / 2U)),
                                                  (uint16_t)(EEPROM_PARAM_USER_SIZE / 2U)))
        {
            return 0;
        }
    }
    if((new_power_mode == eSET_BAT_MODE) &&
       ((power_mode_changed != 0) || (mppt_switch_changed != 0) || (bat_type_changed != 0)))
    {
        eeprom_note_battery_profile_reload_pending();
        if((bat_return_type_valid != 0U) &&
           ((writes_power_mode != 0) || (writes_mppt_switch != 0)) &&
           (old_power_mode != eSET_BAT_MODE))
        {
            WG_COM_V2_SET_DATA_UINT(bat_return_type_a, wg_com_v2_ctrl.InpBatyType);
            WG_COM_V2_SET_DATA_UINT(bat_return_type_b, wg_com_v2_ctrl.OutBatyType);
        }
        (void)eeprom_apply_battery_mode_profiles();
        if((boot_time_a_changed != 0U) ||
           (boot_time_b_changed != 0U) ||
           (soft_start_a_changed != 0U) ||
           (soft_start_b_changed != 0U))
        {
            if(boot_time_a_changed != 0U)
            {
                WG_COM_V2_SET_DATA_UINT(written_boot_time_a, wg_com_v2_ctrl.SetBootTimeA);
            }
            if(boot_time_b_changed != 0U)
            {
                WG_COM_V2_SET_DATA_UINT(written_boot_time_b, wg_com_v2_ctrl.SetBootTimeB);
            }
            if(soft_start_a_changed != 0U)
            {
                WG_COM_V2_SET_DATA_UINT(written_soft_start_a, wg_com_v2_ctrl.SetOnCurrStartTimeA);
            }
            if(soft_start_b_changed != 0U)
            {
                WG_COM_V2_SET_DATA_UINT(written_soft_start_b, wg_com_v2_ctrl.SetOnCurrStartTimeB);
            }
            if(!eeprom_save_current_timing_profile())
            {
                return 0;
            }
        }
        request_update_parameter();
    }
    if(!eeprom_commit_current_pages_for_range(addr, count))
    {
        return 0;
    }
    return 1;
}

uint8_t wg_com_v2_write_registers(uint16_t addr, uint16_t count, const uint8_t *data)
{
    return unified_write(addr, count, data);
}

// 命令处理函数
static void handle_read_command(void)
{
    uint16_t start_addr = get_uint16(&wg_com_rx_buffer[2]);
    uint16_t reg_count = get_uint16(&wg_com_rx_buffer[4]);

    wg_com_tx_buffer[0] = wg_com_rx_buffer[0];          // 从机地址
    wg_com_tx_buffer[1] = WG_COM_V2_CMD_READ; // 功能码

    if (unified_read(start_addr, reg_count, &wg_com_tx_buffer[3]))
    {
        wg_com_tx_buffer[2] = reg_count * 2; // 字节数
        uint16_t crc = ModBusCRC16(wg_com_tx_buffer, 3 + reg_count * 2);
        set_uint16(&wg_com_tx_buffer[3 + reg_count * 2], crc);
        wg_com_tx_buffer_cnt = 5 + reg_count * 2;
        return;
    }

    // 错误处理
    wg_com_tx_buffer[1] |= 0x80; // 设置错误标志
    wg_com_tx_buffer[2] = 0x02;  // 非法数据地址
    uint16_t crc = ModBusCRC16(wg_com_tx_buffer, 3);
    set_uint16(&wg_com_tx_buffer[3], crc);
    wg_com_tx_buffer_cnt = 5;
}

static void handle_write_data_command(void)
{
    uint16_t reg_addr = get_uint16(&wg_com_rx_buffer[2]);
    uint16_t reg_value = get_uint16(&wg_com_rx_buffer[4]);

    memcpy(wg_com_tx_buffer, wg_com_rx_buffer, 6); // 回显

    uint8_t data[2];
    set_uint16(data, reg_value);

    if (unified_write(reg_addr, 1, data))
    {
        uint16_t crc = ModBusCRC16(wg_com_tx_buffer, 6);
        set_uint16(&wg_com_tx_buffer[6], crc);
        wg_com_tx_buffer_cnt = 8;
        return;
    }

    // 错误处理
    wg_com_tx_buffer[1] |= 0x80;
    wg_com_tx_buffer[2] = 0x02;
    uint16_t crc = ModBusCRC16(wg_com_tx_buffer, 3);
    set_uint16(&wg_com_tx_buffer[3], crc);
    wg_com_tx_buffer_cnt = 5;
}

static void handle_write_str_command(void)
{
    uint16_t start_addr = get_uint16(&wg_com_rx_buffer[2]);
    uint16_t reg_count = get_uint16(&wg_com_rx_buffer[4]);
    uint8_t byte_count = wg_com_rx_buffer[6];

    if (byte_count != reg_count * 2)
    {
        wg_com_tx_buffer[0] = host_addr;
        wg_com_tx_buffer[1] = WG_COM_V2_CMD_WRITE_STR | 0x80;
        wg_com_tx_buffer[2] = 0x03; // 非法数据值
        uint16_t crc = ModBusCRC16(wg_com_tx_buffer, 3);
        set_uint16(&wg_com_tx_buffer[3], crc);
        wg_com_tx_buffer_cnt = 5;
        return;
    }

    memcpy(wg_com_tx_buffer, wg_com_rx_buffer, 6); // 回显

    if (unified_write(start_addr, reg_count, &wg_com_rx_buffer[7]))
    {
        uint16_t crc = ModBusCRC16(wg_com_tx_buffer, 6);
        set_uint16(&wg_com_tx_buffer[6], crc);
        wg_com_tx_buffer_cnt = 8;
        return;
    }

    // 错误处理
    wg_com_tx_buffer[1] |= 0x80;
    wg_com_tx_buffer[2] = 0x02;
    uint16_t crc = ModBusCRC16(wg_com_tx_buffer, 3);
    set_uint16(&wg_com_tx_buffer[3], crc);
    wg_com_tx_buffer_cnt = 5;
}

static void process_command(void)
{
    memset(wg_com_tx_buffer, 0, sizeof(wg_com_tx_buffer));
    wg_com_tx_buffer_cnt = 0;

    uint8_t cmd = wg_com_rx_buffer[1];
    switch (cmd)
    {
    case WG_COM_V2_CMD_READ:
        handle_read_command();
        break;
    case WG_COM_V2_CMD_WRITE_DATA:
        handle_write_data_command();
        break;
    case WG_COM_V2_CMD_WRITE_STR:
        handle_write_str_command();
        break;
    default:
        break;
    }
}

#ifdef IS_PLECS

void wg_com_v2_init(void)
{
    WG_COM_V2_SET_DATA(host_addr, wg_com_v2_product_info.Address);
    WG_COM_V2_SET_DATA(1, wg_com_v2_ctrl.PowerOnOff); // 默认关机
    WG_COM_V2_SET_DATA(100, wg_com_v2_param.SetInsideTemp);
    WG_COM_V2_SET_DATA(100, wg_com_v2_param.SetOutsideTemp);
    WG_COM_V2_SET_DATA(20.0f, wg_com_v2_param.SetOutOVP);
    WG_COM_V2_SET_DATA(9.0f, wg_com_v2_param.SetInpUvlo);
    WG_COM_V2_SET_DATA(100, wg_com_v2_param.SetTemp2);
    WG_COM_V2_SET_DATA_UINT(8.00f, wg_com_v2_param.SleepExitVoltage);
    WG_COM_V2_SET_DATA_UINT(60U, wg_com_v2_param.AgmReverseCcRampMinutes);
    set_uint16((uint8_t *)&wg_com_v2_param.SleepExitVoltageHigh,
               (uint16_t)(get_uint16((uint8_t *)&wg_com_v2_param.SetInpUvlo) + 50U));
    WG_COM_V2_SET_DATA_UINT(0U, wg_com_v2_param.FastCharge48VEnable);
}

REG_INIT(wg_com_v2_init)
void wg_com_v2_run(void)
{
    static uint32_t time = 0;
    time++;
    if (time < 2000)
    {
        WG_COM_V2_SET_DATA(0, wg_com_v2_ctrl.SetChargMode);
    }
    else
    {
        WG_COM_V2_SET_DATA(1, wg_com_v2_ctrl.SetChargMode); // 模拟充电模式
    }
}
#else

#include "gpio.h"

static void usart_send_byte(usart_output_port_t port, uint8_t data)
{
    switch(port)
    {
    case OUTPUT_USART0:
        while(USART_GetStatus(CM_USART1, USART_FLAG_TX_EMPTY) == 0);
        CM_USART1->TDR = data;
        while(USART_GetStatus(CM_USART1, USART_FLAG_TX_EMPTY) == 0);
        break;
    case OUTPUT_USART2:
        while(USART_GetStatus(CM_USART2, USART_FLAG_TX_EMPTY) == 0);
        CM_USART2->TDR = data;
        while(USART_GetStatus(CM_USART2, USART_FLAG_TX_EMPTY) == 0);
        break;
    default:
        break;
    }
}

static void usart_light_printf(usart_output_port_t port, const char *fmt, va_list args)
{
    const char *str;

    if(fmt == NULL)
    {
        return;
    }

    if(strcmp(fmt, "%c") == 0)
    {
        usart_send_byte(port, (uint8_t)va_arg(args, int));
    }
    else if(strcmp(fmt, "%s") == 0)
    {
        str = va_arg(args, const char *);
        if(str != NULL)
        {
            while(*str != '\0')
            {
                usart_send_byte(port, (uint8_t)*str);
                str++;
            }
        }
    }
    else
    {
        while(*fmt != '\0')
        {
            usart_send_byte(port, (uint8_t)*fmt);
            fmt++;
        }
    }
}

void usart0_printf(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    g_output_port = OUTPUT_USART0;
    usart_light_printf(OUTPUT_USART0, fmt, args);
    va_end(args);
}

void usart2_printf(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    g_output_port = OUTPUT_USART2;
    usart_light_printf(OUTPUT_USART2, fmt, args);
    va_end(args);
}
// 安全增加计数器（防止溢出）
static inline void safe_increment(uint32_t *counter, uint32_t max)
{
    if (*counter < max)
        (*counter)++;
}
static uint32_t usart0_delay = 0;
uint8_t wg_com_v2_send_rs485_raw(const uint8_t *data, uint16_t len)
{
    uint16_t index;

    if ((data == NULL) || (len == 0U) || (len > WG_COM_V2_BUFFER_SIZE))
    {
        return 0U;
    }

    gpio_set_re(1);
    for (index = 0U; index < len; index++)
    {
        usart0_printf("%c", data[index]);
    }

    usart0_delay = 0U;
    while (USART_GetStatus(CM_USART1, USART_FLAG_TX_CPLT) == 0)
    {
        safe_increment(&usart0_delay, USART0_DELAY_CONT);
        if (usart0_delay >= USART0_DELAY_CONT)
        {
            break;
        }
    }
    gpio_set_re(0);

    return 1U;
}

#if (APP_PARALLEL_RS485_FEATURES == 1)
static uint8_t wg_com_v2_parallel_time_reached(uint32_t due_ms)
{
    return (((uint32_t)(systemtime - due_ms)) < 0x80000000UL) ? 1U : 0U;
}

static uint8_t wg_com_v2_parallel_rs485_crc_ok(const uint8_t *frame, uint16_t len)
{
    uint16_t crc;

    if ((frame == NULL) || (len < 5U))
    {
        return 0U;
    }

    crc = ModBusCRC16(frame, (uint16_t)(len - 2U));
    if ((frame[(uint16_t)(len - 2U)] == (uint8_t)((crc >> 8U) & 0x00FFU)) &&
        (frame[(uint16_t)(len - 1U)] == (uint8_t)(crc & 0x00FFU)))
    {
        return 1U;
    }

    return 0U;
}

static void wg_com_v2_dispatch_parallel_rs485_stream(void)
{
    uint32_t offset = 0UL;
    const uint16_t frame_len = 13U;

    while ((offset + frame_len) <= wg_com_rx_buffer_cnt)
    {
        if ((wg_com_rx_buffer[offset] == WG_COM_V2_BROADCAST_ADDR) &&
            ((wg_com_rx_buffer[offset + 1UL] == 0x41U) ||
             (wg_com_rx_buffer[offset + 1UL] == 0x42U)) &&
            (wg_com_rx_buffer[offset + 2UL] >= 8U) &&
            (wg_com_v2_parallel_rs485_crc_ok(&wg_com_rx_buffer[offset], frame_len) != 0U))
        {
            parallel_mode_on_rs485_frame(&wg_com_rx_buffer[offset], frame_len);
            offset += frame_len;
        }
        else
        {
            offset++;
        }
    }
}
static void wg_com_v2_parallel_broadcast_reply_tick(void)
{
    uint16_t len = 0U;
    uint8_t buffer[WG_COM_V2_BUFFER_SIZE];

    if (wg_com_v2_parallel_broadcast_reply_pending == 0U)
    {
        return;
    }

    if (wg_com_v2_parallel_time_reached(wg_com_v2_parallel_broadcast_reply_due_ms) == 0U)
    {
        return;
    }

    len = wg_com_v2_parallel_broadcast_reply_len;
    if ((len == 0U) || (len > WG_COM_V2_BUFFER_SIZE))
    {
        wg_com_v2_parallel_broadcast_reply_pending = 0U;
        return;
    }

    (void)memcpy(buffer, wg_com_v2_parallel_broadcast_reply_buffer, len);
    wg_com_v2_parallel_broadcast_reply_pending = 0U;
    wg_com_v2_parallel_broadcast_reply_len = 0U;
    (void)wg_com_v2_send_rs485_raw(buffer, len);
}

static uint8_t wg_com_v2_parallel_get_broadcast_target(uint8_t cmd,
                                                       uint16_t *addr,
                                                       uint16_t *count)
{
    if ((addr == NULL) || (count == NULL))
    {
        return 0U;
    }

    if ((cmd == WG_COM_V2_CMD_READ) && (wg_com_rx_buffer_cnt >= 8U))
    {
        *addr = get_uint16(&wg_com_rx_buffer[2]);
        *count = get_uint16(&wg_com_rx_buffer[4]);
        return 1U;
    }

    if ((cmd == WG_COM_V2_CMD_WRITE_DATA) && (wg_com_rx_buffer_cnt >= 8U))
    {
        *addr = get_uint16(&wg_com_rx_buffer[2]);
        *count = 1U;
        return 1U;
    }

    if ((cmd == WG_COM_V2_CMD_WRITE_STR) && (wg_com_rx_buffer_cnt >= 9U))
    {
        *addr = get_uint16(&wg_com_rx_buffer[2]);
        *count = get_uint16(&wg_com_rx_buffer[4]);
        return 1U;
    }

    return 0U;
}

static void wg_com_v2_parallel_rewrite_response_addr(uint8_t response_addr)
{
    uint16_t crc = 0U;

    if (wg_com_tx_buffer_cnt < 5U)
    {
        return;
    }

    wg_com_tx_buffer[0] = response_addr;
    crc = ModBusCRC16(wg_com_tx_buffer, (uint16_t)(wg_com_tx_buffer_cnt - 2U));
    set_uint16(&wg_com_tx_buffer[(uint16_t)(wg_com_tx_buffer_cnt - 2U)], crc);
}

static void wg_com_v2_parallel_schedule_broadcast_reply(void)
{
    uint16_t len = 0U;
    uint16_t delay_ms = 0U;

    if ((wg_com_tx_buffer_cnt == 0U) || (wg_com_tx_buffer_cnt > WG_COM_V2_BUFFER_SIZE))
    {
        return;
    }

    len = (uint16_t)wg_com_tx_buffer_cnt;
    (void)memcpy(wg_com_v2_parallel_broadcast_reply_buffer, wg_com_tx_buffer, len);
    wg_com_v2_parallel_broadcast_reply_len = len;
    delay_ms = parallel_mode_get_rs485_broadcast_reply_delay_ms();
    wg_com_v2_parallel_broadcast_reply_due_ms = systemtime + (uint32_t)delay_ms;
    wg_com_v2_parallel_broadcast_reply_pending = 1U;
}
#endif
void process_usart_dma_input(const usart_dma_port_t *port)
{
    uint8_t *rx_buffer = wg_com_usart2_rx_buffer;
    uint32_t *rx_buffer_cnt = &wg_com_usart2_rx_buffer_cnt;

    if (port->USARTx == OUTPUT_USART0)
    {
        rx_buffer = wg_com_usart0_rx_buffer;
        rx_buffer_cnt = &wg_com_usart0_rx_buffer_cnt;
    }
    wg_com_v2_recover_usart_rx_error(port, rx_buffer, rx_buffer_cnt);

    while (*(port->rx_cnt) != USARTX_RX_DMA_CNT(port->dma_channel))
    {
        uint8_t rx_data = port->dma_buffer[port->buffer_size - *(port->rx_cnt)];
        (*(port->rx_cnt))--;
        (*(port->rx_cnt)) = (*(port->rx_cnt) == 0) ? port->buffer_size : (*(port->rx_cnt));
        rx_buffer[*rx_buffer_cnt] = rx_data;
        (*rx_buffer_cnt)++;
        if (*rx_buffer_cnt >= WG_COM_V2_BUFFER_SIZE)
        {
            *rx_buffer_cnt = 0;
        }
        if((port->USARTx == OUTPUT_USART2) &&
           (*rx_buffer_cnt >= 2U) &&
           ((rx_buffer[0] == host_addr) || (rx_buffer[0] == WG_COM_V2_BROADCAST_ADDR)) &&
           (wg_com_v2_is_modbus_cmd(rx_buffer[1]) != 0U))
        {
            wg_com_v2_bt_cancel_name_session();
        }
        if((port->USARTx == OUTPUT_USART2) && 
          ((usart_dma_bt_buf.rx_step == 1) || 
           (usart_dma_bt_buf.rx_step == 3)))
        {
            usart_dma_bt_buf.usart_buf[usart_dma_bt_buf.buffer_size++] = rx_data;
            if (usart_dma_bt_buf.buffer_size >= WG_COM_V2_BUFFER_SIZE)
            {
                usart_dma_bt_buf.buffer_size = 0;
            }
        }
        *(port->is_rx_flag) = 1; 
        *(port->timeout) = systemtime;
    }

    if (((*(port->timeout)+20) < systemtime) && (*(port->is_rx_flag)))
    {
        *(port->is_rx_flag) = 0;

        if (*rx_buffer_cnt < MODBUS_MIN_FRAME_LEN)
        {
            memset(rx_buffer, 0, WG_COM_V2_BUFFER_SIZE);
            *rx_buffer_cnt = 0;
            return;
        }

        memset(wg_com_rx_buffer, 0, sizeof(wg_com_rx_buffer));
        (void)memcpy(wg_com_rx_buffer, rx_buffer, *rx_buffer_cnt);
        wg_com_rx_buffer_cnt = *rx_buffer_cnt;

        uint16_t *rx_crc = (uint16_t *)&wg_com_rx_buffer[wg_com_rx_buffer_cnt - 2];
        uint16_t cal_crc = ModBusCRC16(wg_com_rx_buffer, wg_com_rx_buffer_cnt - 2);
        set_uint16((uint8_t *)&cal_crc, cal_crc);
        WG_COM_V2_GET_DATA_UINT(host_addr, wg_com_v2_product_info.Address);  
#if (APP_PARALLEL_RS485_FEATURES == 1)
        if (port->USARTx == OUTPUT_USART0)
        {
            wg_com_v2_dispatch_parallel_rs485_stream();
        }
#endif
        if (*rx_crc == cal_crc)
        {
#if (APP_PARALLEL_RS485_FEATURES == 1)
            if (port->USARTx == OUTPUT_USART0)
            {
                parallel_mode_on_rs485_frame(wg_com_rx_buffer, (uint16_t)wg_com_rx_buffer_cnt);
            }
#endif
        }

        if ((*rx_crc == cal_crc) &&
            (wg_com_v2_is_accepted_addr(port->USARTx, wg_com_rx_buffer[0]) != 0U))
        {
            uint8_t is_broadcast = (wg_com_rx_buffer[0] == WG_COM_V2_BROADCAST_ADDR) ? 1U : 0U;
            uint8_t cmd = wg_com_rx_buffer[1];
#if (APP_PARALLEL_RS485_FEATURES == 1)
            uint8_t parallel_broadcast_reply = 0U;
            uint16_t parallel_broadcast_addr = 0U;
            uint16_t parallel_broadcast_count = 0U;

            if ((is_broadcast != 0U) &&
                (port->USARTx == OUTPUT_USART0) &&
                (wg_com_v2_parallel_get_broadcast_target(cmd, &parallel_broadcast_addr, &parallel_broadcast_count) != 0U))
            {
                parallel_broadcast_reply = parallel_mode_should_reply_rs485_broadcast(cmd,
                                                                                      parallel_broadcast_addr,
                                                                                      parallel_broadcast_count);
            }
#endif

            if ((is_broadcast == 0U) ||
                (port->USARTx == OUTPUT_USART2) ||
                (cmd == WG_COM_V2_CMD_WRITE_DATA) ||
                (cmd == WG_COM_V2_CMD_WRITE_STR)
#if (APP_PARALLEL_RS485_FEATURES == 1)
                || (parallel_broadcast_reply != 0U)
#endif
               )
            {
                wg_com_v2_active_port = port->USARTx;
                process_command();
                wg_com_v2_active_port = OUTPUT_USART0;
            }

#if (APP_PARALLEL_RS485_FEATURES == 1)
            if ((is_broadcast != 0U) &&
                (port->USARTx == OUTPUT_USART0) &&
                (parallel_broadcast_reply != 0U) &&
                (wg_com_tx_buffer_cnt != 0U))
            {
                uint8_t response_addr = parallel_mode_get_rs485_runtime_addr();
                if (response_addr != 0U)
                {
                    wg_com_v2_parallel_rewrite_response_addr(response_addr);
                    wg_com_v2_parallel_schedule_broadcast_reply();
                }
                wg_com_tx_buffer_cnt = 0U;
            }
#endif

            if ((is_broadcast != 0U) &&
                (port->USARTx == OUTPUT_USART0))
            {
                wg_com_tx_buffer_cnt = 0U;
            }
                  
            if ((port->my_printf != NULL) && (wg_com_tx_buffer_cnt != 0U))
            {
                if(port->USARTx == OUTPUT_USART0)
                {
                    gpio_set_re(1);
                    for (uint32_t i = 0; i < wg_com_tx_buffer_cnt; i++)
                    {
                        port->my_printf("%c", wg_com_tx_buffer[i]); // 按字节输出
                    }
                    usart0_delay = 0;
                    while(USART_GetStatus(CM_USART1, USART_FLAG_TX_CPLT) == 0)
                    {
                        safe_increment(&usart0_delay,USART0_DELAY_CONT);
                        if(usart0_delay >= USART0_DELAY_CONT)
                        {
                            break;
                        }
                    }
                    gpio_set_re(0);
                }
                else
                {
                    for (uint32_t i = 0; i < wg_com_tx_buffer_cnt; i++)
                    {
                        port->my_printf("%c", wg_com_tx_buffer[i]); // 按字节输出
                    }
                }
            }
        }

        memset(rx_buffer, 0, WG_COM_V2_BUFFER_SIZE);
        *rx_buffer_cnt = 0;
        memset(wg_com_rx_buffer, 0, sizeof(wg_com_rx_buffer));
        wg_com_rx_buffer_cnt = 0;
    }
    uint16_t BtNameValue = 0;
    WG_COM_V2_GET_DATA_UINT(BtNameValue, wg_com_v2_product_info.BtName); 
    if(port->USARTx == OUTPUT_USART2)
    {
        if(BtNameValue == 1)
        {
            BtNameValue = 0;
            WG_COM_V2_SET_DATA_UINT(BtNameValue, wg_com_v2_product_info.BtName); 
            usart_dma_bt_buf.rx_step = 1;
            usart_dma_bt_buf.rx_data_step = 1;
            usart_dma_bt_buf.buffer_size = 0;
            memset((uint8_t*)usart_dma_bt_buf.usart_buf, 0, sizeof(usart_dma_bt_buf.usart_buf));
            memset(&usart_dma_bt_buf.bt_name, 0, sizeof(usart_dma_bt_buf.bt_name));
            BT_DBG(BT_DBG_STAGE_TRIGGER, APP_DBG_RESULT_START, 1U);
            BT_DBG(BT_DBG_STAGE_QUERY_TX, APP_DBG_RESULT_START, '?');
            port->my_printf("%s", "AT+NAME?");
        }
        if(usart_dma_bt_buf.rx_step == 2)
        {
            char buf[20];
            uint16_t sn_word = 0;
            uint8_t valid = 1;
            usart_dma_bt_buf.rx_step = 3;
            usart_dma_bt_buf.buffer_size = 0;
            memset((uint8_t*)usart_dma_bt_buf.usart_buf, 0, sizeof(usart_dma_bt_buf.usart_buf));
            memset(&buf, 0, sizeof(buf));
            for(uint16_t i = 0; i < 10U; i++)
            {
                sn_word = get_uint16((uint8_t *)&wg_com_v2_product_info.SnSerial[i]);
                buf[i * 2U] = (char)((sn_word >> 8) & 0xFFU);
                buf[(i * 2U) + 1U] = (char)(sn_word & 0xFFU);
            }
            if((buf[0] != 'W') || (buf[1] != 'G') || (buf[4] != '-') || (buf[13] != '-'))
            {
                valid = 0;
            }
            buf[2] = 'B';
            buf[3] = 'T';
            usart_dma_bt_buf.bt_name[0] = 'A';
            usart_dma_bt_buf.bt_name[1] = 'T';
            usart_dma_bt_buf.bt_name[2] = '+';
            usart_dma_bt_buf.bt_name[3] = 'N';
            usart_dma_bt_buf.bt_name[4] = 'A';
            usart_dma_bt_buf.bt_name[5] = 'M';
            usart_dma_bt_buf.bt_name[6] = 'E';
            usart_dma_bt_buf.bt_name[7] = '=';
            for(uint16_t i = 0; i < sizeof(buf); i++)
            {
                usart_dma_bt_buf.bt_name[i+8] = buf[i];
                if((buf[i] < 0x20) || (buf[i] > 0x7E))
                {
                    valid = 0;
                }
            }
            if(valid != 0U)
            {
                BT_DBG(BT_DBG_STAGE_NAME_TX, APP_DBG_RESULT_START, 28U);
                usart_dma_bt_buf.rx_step = 3;
                usart_dma_bt_buf.rx_data_step = 3;
                for (uint32_t i = 0; i < 28U; i++)
                {
                    port->my_printf("%c", usart_dma_bt_buf.bt_name[i]);
                }
            }
            else
            {
                BT_DBG(BT_DBG_STAGE_NAME_TX, APP_DBG_RESULT_FAIL, 0U);
                usart_dma_bt_buf.rx_step = 0xff;
            }
        }
    }
}
static uint8_t wg_com_v2_is_accepted_addr(usart_output_port_t port, uint8_t rx_addr)
{
#if (APP_PARALLEL_RS485_FEATURES == 1)
    uint8_t runtime_addr = 0U;

    if (port == OUTPUT_USART0)
    {
        runtime_addr = parallel_mode_get_rs485_runtime_addr();
        if (runtime_addr != 0U)
        {
            if ((rx_addr == runtime_addr) || (rx_addr == WG_COM_V2_BROADCAST_ADDR))
            {
                return 1U;
            }
            return 0U;
        }
    }
#endif

    if ((rx_addr == host_addr) || (rx_addr == WG_COM_V2_BROADCAST_ADDR))
    {
        return 1U;
    }

    return 0U;
}

void wg_com_v2_run(void)
{
    static uint32_t rx2_data_cnt = USART2_RX_BUFFER_SIZE;
    static uint8_t is_rx2 = 0;
    static uint32_t timeout2 = 0;

    static uint32_t rx0_data_cnt = USART0_RX_BUFFER_SIZE;
    static uint8_t is_rx0 = 0;
    static uint32_t timeout0 = 0;

    static const usart_dma_port_t usart2_port = {
        .dma_buffer = usart2_rx_buffer,
        .buffer_size = USART2_RX_BUFFER_SIZE,
#ifdef HC32F334
        .dma_channel = DMA_CH3,
#else
        .dma_channel = DMA_CH2,
#endif
        .rx_cnt = &rx2_data_cnt,
        .is_rx_flag = &is_rx2,
        .timeout = &timeout2,
        .tag = "usart2",
        .my_printf = usart2_printf,
        .USARTx = OUTPUT_USART2};

    
    static const usart_dma_port_t usart0_port = {
        .dma_buffer = usart0_rx_buffer,
        .buffer_size = USART0_RX_BUFFER_SIZE,
#ifdef HC32F334
        .dma_channel = DMA_CH1,
#else
        .dma_channel = DMA_CH4,
#endif
        .rx_cnt = &rx0_data_cnt,
        .is_rx_flag = &is_rx0,
        .timeout = &timeout0,
        .tag = "usart0",
        .my_printf = usart0_printf,
        .USARTx = OUTPUT_USART0};
 
    process_usart_dma_input(&usart2_port);
    process_usart_dma_input(&usart0_port);
#if (APP_PARALLEL_RS485_FEATURES == 1)
    wg_com_v2_parallel_broadcast_reply_tick();
#endif
}

#endif

REG_TASK(1, wg_com_v2_run)

void get_bt_data_run(void)
{
    static uint16_t get_data_delay =0;
    int result;
    char *token;
    switch(usart_dma_bt_buf.rx_step)
    {
        case 0:
            break;
        case 1:
            if(++get_data_delay >= 100)
            {
                get_data_delay = 0;
                BT_DBG(BT_DBG_STAGE_QUERY_RX,
                       usart_dma_bt_buf.buffer_size == 0 ? APP_DBG_RESULT_FAIL : APP_DBG_RESULT_START,
                       usart_dma_bt_buf.buffer_size == 0 ? 0U : usart_dma_bt_buf.usart_buf[0]);
                token = strtok((char*)usart_dma_bt_buf.usart_buf, "\r\n");
                usart_dma_bt_buf.rx_data_step = 0;
                while(token != NULL) {
                    switch(usart_dma_bt_buf.rx_data_step)
                    {
                        case 0:
                            result = strcmp(token, "AT+NAME?");
                            if(result != 0)
                            {
                                BT_DBG(BT_DBG_STAGE_ERROR, APP_DBG_RESULT_FAIL, usart_dma_bt_buf.rx_data_step);
                                usart_dma_bt_buf.rx_step = 0xff;
                                return;
                            }
                            usart_dma_bt_buf.rx_data_step = 1;
                            break;
                        case 1:
                            if(strlen(token) > 26)
                            {
                                BT_DBG(BT_DBG_STAGE_ERROR, APP_DBG_RESULT_FAIL, usart_dma_bt_buf.rx_data_step);
                                usart_dma_bt_buf.rx_step = 0xff;
                                return;
                            }
                            for(uint16_t i = 0;i < strlen(token);i++)
                            {
                                usart_dma_bt_buf.bt_name[i] = usart_dma_bt_buf.usart_buf[strlen("AT+NAME?\r\n")+i];
                            }
                            usart_dma_bt_buf.rx_data_step = 2;
                            break;
                        case 2:
                            result = strcmp(token, "OK");
                            if(result != 0)
                            {
                                BT_DBG(BT_DBG_STAGE_ERROR, APP_DBG_RESULT_FAIL, usart_dma_bt_buf.rx_data_step);
                                usart_dma_bt_buf.rx_step = 0xff;
                                return;
                            }
                            usart_dma_bt_buf.rx_data_step = 3;
                            break;
                        case 3:
                            usart_dma_bt_buf.rx_data_step = 4;
                            return;
                    }
                    token = strtok(NULL, "\r\n");
                }
                if(usart_dma_bt_buf.rx_data_step == 3)
                {
                    BT_DBG(BT_DBG_STAGE_QUERY_RX, APP_DBG_RESULT_OK, usart_dma_bt_buf.buffer_size);
                    usart_dma_bt_buf.rx_step = 2;
                }
                else
                {
                    BT_DBG(BT_DBG_STAGE_QUERY_RX, APP_DBG_RESULT_FAIL, usart_dma_bt_buf.rx_data_step);
                    usart_dma_bt_buf.rx_step = 0;
                }
            }
            break;
        case 3:
            if(++get_data_delay >= 100)
            {
                get_data_delay = 0;
                token = strtok((char*)usart_dma_bt_buf.usart_buf, "\r\n");
                result = 1;
                while(token != NULL)
                {
                    if(strstr(token, "OK") != NULL)
                    {
                        result = 0;
                        break;
                    }
                    token = strtok(NULL, "\r\n");
                }
                if(result != 0)
                {
                    BT_DBG(BT_DBG_STAGE_NAME_RX, APP_DBG_RESULT_FAIL,
                           usart_dma_bt_buf.buffer_size == 0 ? 0U : usart_dma_bt_buf.usart_buf[0]);
                    usart_dma_bt_buf.rx_step = 0xff;
                    return;
                }
                BT_DBG(BT_DBG_STAGE_NAME_RX, APP_DBG_RESULT_OK, usart_dma_bt_buf.buffer_size);
                usart_dma_bt_buf.rx_data_step = 4;
                usart_dma_bt_buf.rx_step = 0;
            }
            break;
        default:
            BT_DBG(BT_DBG_STAGE_ERROR, APP_DBG_RESULT_FAIL, usart_dma_bt_buf.rx_step);
            get_data_delay = 0;
            usart_dma_bt_buf.buffer_size = 0;
            memset((uint8_t*)usart_dma_bt_buf.usart_buf, 0, sizeof(usart_dma_bt_buf.usart_buf));
            usart_dma_bt_buf.rx_data_step = 0;
            usart_dma_bt_buf.rx_step = 0;
            break;
    }
}

REG_TASK(10, get_bt_data_run)













