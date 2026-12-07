#include "wokwi-api.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <math.h>

#define UART_BAUD 9600
#define SIM_TIME_ACCEL 60.0f /* 1s sim tick = 60s appliance time so kWh visibly advances */

typedef struct
{
    pin_t rx;
    pin_t tx;
    uart_dev_t uart;
    uint8_t rx_buf[64];
    size_t rx_len;
    uint32_t tick;
    float voltage_v;
    float current_a;
    float power_w;
    double energy_wh_acc;
    float frequency_hz;
    float pf;
    uint16_t alarm;
} pzem_chip_t;

static uint16_t modbus_crc16(const uint8_t *buf, size_t len)
{
    uint16_t crc = 0xFFFF;
    for (size_t pos = 0; pos < len; pos++)
    {
        crc ^= (uint16_t)buf[pos];
        for (int i = 8; i != 0; i--)
        {
            if ((crc & 0x0001) != 0)
            {
                crc >>= 1;
                crc ^= 0xA001;
            }
            else
            {
                crc >>= 1;
            }
        }
    }
    return crc;
}

static void update_appliance_model(pzem_chip_t *chip)
{
    uint32_t phase_tick = chip->tick % 35;
    float ripple = 12.0f * sinf((float)chip->tick * 0.85f);
    float target_w = 110.0f;
    float target_pf = 0.92f;

    if (phase_tick < 6)
    {
        /* Low load: standby + router + fridge compressor */
        target_w = 110.0f + ripple;
        target_pf = 0.86f;
    }
    else if (phase_tick < 13)
    {
        /* Medium load: TV/workstation + fan */
        target_w = 430.0f + ripple * 1.8f;
        target_pf = 0.94f;
    }
    else if (phase_tick < 21)
    {
        /* High load: 1850W electric kettle boiling */
        target_w = 1850.0f + ripple * 1.5f;
        target_pf = 0.99f;
    }
    else if (phase_tick < 28)
    {
        /* Medium load: washing / cooking cycle */
        target_w = 780.0f + ripple * 2.0f;
        target_pf = 0.95f;
    }
    else
    {
        /* Low load: back to standby/idle */
        target_w = 105.0f + ripple;
        target_pf = 0.87f;
    }

    if (target_w < 15.0f)
        target_w = 15.0f;

    chip->voltage_v = 230.0f + 2.5f * sinf((float)chip->tick * 0.35f);
    chip->frequency_hz = 50.0f + 0.08f * cosf((float)chip->tick * 0.5f);
    chip->pf = target_pf;
    chip->power_w = target_w;
    chip->current_a = chip->power_w / (chip->voltage_v * chip->pf);
    chip->alarm = (chip->power_w >= 2200.0f) ? 0xFFFF : 0x0000;

    /* Integrate Wh over 1 second * SIM_TIME_ACCEL */
    double dt_hours = (1.0 * (double)SIM_TIME_ACCEL) / 3600.0;
    chip->energy_wh_acc += (double)chip->power_w * dt_hours;
    chip->tick++;
}

static void send_modbus_response(pzem_chip_t *chip)
{
    update_appliance_model(chip);

    uint16_t v_raw = (uint16_t)(chip->voltage_v * 10.0f + 0.5f);
    uint32_t i_raw = (uint32_t)(chip->current_a * 1000.0f + 0.5f);
    uint32_t p_raw = (uint32_t)(chip->power_w * 10.0f + 0.5f);
    uint32_t e_raw = (uint32_t)(chip->energy_wh_acc + 0.5);
    uint16_t f_raw = (uint16_t)(chip->frequency_hz * 10.0f + 0.5f);
    uint16_t pf_raw = (uint16_t)(chip->pf * 100.0f + 0.5f);

    uint8_t frame[25];
    frame[0] = 0x01;
    frame[1] = 0x04;
    frame[2] = 0x14; /* 20 byte payload */

    frame[3] = (uint8_t)((v_raw >> 8) & 0xFF);
    frame[4] = (uint8_t)(v_raw & 0xFF);

    frame[5] = (uint8_t)(i_raw & 0xFF);
    frame[6] = (uint8_t)((i_raw >> 8) & 0xFF);
    frame[7] = (uint8_t)((i_raw >> 16) & 0xFF);
    frame[8] = (uint8_t)((i_raw >> 24) & 0xFF);

    frame[9] = (uint8_t)(p_raw & 0xFF);
    frame[10] = (uint8_t)((p_raw >> 8) & 0xFF);
    frame[11] = (uint8_t)((p_raw >> 16) & 0xFF);
    frame[12] = (uint8_t)((p_raw >> 24) & 0xFF);

    frame[13] = (uint8_t)(e_raw & 0xFF);
    frame[14] = (uint8_t)((e_raw >> 8) & 0xFF);
    frame[15] = (uint8_t)((e_raw >> 16) & 0xFF);
    frame[16] = (uint8_t)((e_raw >> 24) & 0xFF);

    frame[17] = (uint8_t)((f_raw >> 8) & 0xFF);
    frame[18] = (uint8_t)(f_raw & 0xFF);

    frame[19] = (uint8_t)((pf_raw >> 8) & 0xFF);
    frame[20] = (uint8_t)(pf_raw & 0xFF);

    frame[21] = (uint8_t)((chip->alarm >> 8) & 0xFF);
    frame[22] = (uint8_t)(chip->alarm & 0xFF);

    uint16_t crc = modbus_crc16(frame, 23);
    frame[23] = (uint8_t)(crc & 0xFF);
    frame[24] = (uint8_t)((crc >> 8) & 0xFF);

    uart_write(chip->uart, frame, sizeof(frame));
    printf("[chip-pzem004t] 25B frame: %.1fV, %.3fA, %.1fW, %luWh, %.1fHz\n",
           chip->voltage_v, chip->current_a, chip->power_w,
           (unsigned long)e_raw, chip->frequency_hz);
}

static void on_uart_rx(void *user_data, uint8_t byte)
{
    pzem_chip_t *chip = (pzem_chip_t *)user_data;

    static const uint8_t EXPECTED_REQ[8] = {
        0x01, 0x04, 0x00, 0x00, 0x00, 0x0A, 0x0B, 0x70};

    if (chip->rx_len < sizeof(chip->rx_buf))
    {
        chip->rx_buf[chip->rx_len++] = byte;
    }
    else
    {
        chip->rx_buf[0] = byte;
        chip->rx_len = 1;
    }

    if (chip->rx_len >= 8)
    {
        const uint8_t *tail = &chip->rx_buf[chip->rx_len - 8];
        if (memcmp(tail, EXPECTED_REQ, 8) == 0)
        {
            send_modbus_response(chip);
            chip->rx_len = 0;
        }
    }
}

void chip_init(void)
{
    pzem_chip_t *chip = (pzem_chip_t *)calloc(1, sizeof(pzem_chip_t));
    if (!chip)
        return;

    chip->rx = pin_init("RX", INPUT);
    chip->tx = pin_init("TX", OUTPUT);
    chip->voltage_v = 230.0f;
    chip->frequency_hz = 50.0f;
    chip->pf = 0.95f;

    uart_config_t cfg = {
        .rx = chip->rx,
        .tx = chip->tx,
        .baud_rate = UART_BAUD,
        .rx_data = on_uart_rx,
        .user_data = chip};
    chip->uart = uart_init(&cfg);
    printf("[chip-pzem004t] PZEM-004T custom chip initialized at %d baud\n", UART_BAUD);
}