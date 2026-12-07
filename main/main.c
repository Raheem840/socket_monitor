#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "rom/ets_sys.h"

static const char *TAG = "SOCKET_MON";

#define PZEM_UART_NUM UART_NUM_2
#define PZEM_TX_PIN GPIO_NUM_17
#define PZEM_RX_PIN GPIO_NUM_16
#define PZEM_BAUD_RATE 9600
#define PZEM_BUF_SIZE 256

#define LCD_RS_PIN GPIO_NUM_19
#define LCD_E_PIN GPIO_NUM_23
#define LCD_D4_PIN GPIO_NUM_4
#define LCD_D5_PIN GPIO_NUM_25
#define LCD_D6_PIN GPIO_NUM_26
#define LCD_D7_PIN GPIO_NUM_27

#define RGB_R_PIN GPIO_NUM_32
#define RGB_G_PIN GPIO_NUM_33
#define RGB_B_PIN GPIO_NUM_14

#define GRAPH_COLS 8
#define POWER_MAX_SCALE_W 2500.0f
#define LOAD_MED_MIN_W 250.0f
#define LOAD_HIGH_MIN_W 1200.0f

static const gpio_num_t BAR_PINS[5] = {
    GPIO_NUM_13,
    GPIO_NUM_21,
    GPIO_NUM_22,
    GPIO_NUM_18,
    GPIO_NUM_5};

typedef struct
{
    float voltage_v;
    float current_a;
    float power_w;
    uint32_t energy_wh;
    float frequency_hz;
    float pf;
    bool alarm;
} pzem_reading_t;

static uint8_t wave_levels[GRAPH_COLS] = {1, 1, 2, 3, 4, 2, 1, 1};
static uint8_t last_glyph_slot[GRAPH_COLS] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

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

static void lcd_pulse_enable(void)
{
    gpio_set_level(LCD_E_PIN, 1);
    ets_delay_us(1);
    gpio_set_level(LCD_E_PIN, 0);
    ets_delay_us(50);
}

static void lcd_write_nibble(uint8_t nibble)
{
    gpio_set_level(LCD_D4_PIN, (nibble >> 0) & 0x01);
    gpio_set_level(LCD_D5_PIN, (nibble >> 1) & 0x01);
    gpio_set_level(LCD_D6_PIN, (nibble >> 2) & 0x01);
    gpio_set_level(LCD_D7_PIN, (nibble >> 3) & 0x01);
    lcd_pulse_enable();
}

static void lcd_send_byte(uint8_t val, bool is_data)
{
    gpio_set_level(LCD_RS_PIN, is_data ? 1 : 0);
    lcd_write_nibble((val >> 4) & 0x0F);
    lcd_write_nibble(val & 0x0F);
    if (!is_data && (val == 0x01 || val == 0x02))
    {
        vTaskDelay(pdMS_TO_TICKS(2));
    }
}

static void lcd_create_char(uint8_t slot, const uint8_t glyph[8])
{
    slot &= 0x07;
    lcd_send_byte((uint8_t)(0x40 | (slot << 3)), false);
    for (int row = 0; row < 8; row++)
    {
        lcd_send_byte(glyph[row] & 0x1F, true);
    }
}

static void lcd_init(void)
{
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << LCD_RS_PIN) | (1ULL << LCD_E_PIN) |
                        (1ULL << LCD_D4_PIN) | (1ULL << LCD_D5_PIN) |
                        (1ULL << LCD_D6_PIN) | (1ULL << LCD_D7_PIN),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE};
    gpio_config(&io_conf);

    gpio_set_level(LCD_RS_PIN, 0);
    gpio_set_level(LCD_E_PIN, 0);
    vTaskDelay(pdMS_TO_TICKS(40));

    lcd_write_nibble(0x03);
    vTaskDelay(pdMS_TO_TICKS(5));
    lcd_write_nibble(0x03);
    ets_delay_us(150);
    lcd_write_nibble(0x03);
    ets_delay_us(150);
    lcd_write_nibble(0x02);
    ets_delay_us(150);

    lcd_send_byte(0x28, false);
    lcd_send_byte(0x0C, false);
    lcd_send_byte(0x01, false);
    lcd_send_byte(0x06, false);
}

static void lcd_set_cursor(uint8_t col, uint8_t row)
{
    uint8_t addr = (row == 0) ? (0x00 + col) : (0x40 + col);
    lcd_send_byte(0x80 | addr, false);
}

static void lcd_print_line(uint8_t row, const char *text)
{
    char padded[17];
    snprintf(padded, sizeof(padded), "%-16.16s", text);
    lcd_set_cursor(0, row);
    for (int i = 0; i < 16; i++)
    {
        lcd_send_byte((uint8_t)padded[i], true);
    }
}

static void outputs_init(void)
{
    uint64_t mask = (1ULL << RGB_R_PIN) | (1ULL << RGB_G_PIN) | (1ULL << RGB_B_PIN);
    for (int i = 0; i < 5; i++)
    {
        mask |= (1ULL << BAR_PINS[i]);
    }

    gpio_config_t io_conf = {
        .pin_bit_mask = mask,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE};
    gpio_config(&io_conf);

    for (int i = 0; i < 5; i++)
    {
        gpio_set_level(BAR_PINS[i], 0);
    }
    gpio_set_level(RGB_R_PIN, 0);
    gpio_set_level(RGB_G_PIN, 0);
    gpio_set_level(RGB_B_PIN, 0);
}

static void uart_pzem_init(void)
{
    uart_config_t uart_cfg = {
        .baud_rate = PZEM_BAUD_RATE,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT};
    ESP_ERROR_CHECK(uart_param_config(PZEM_UART_NUM, &uart_cfg));
    ESP_ERROR_CHECK(uart_set_pin(PZEM_UART_NUM, PZEM_TX_PIN, PZEM_RX_PIN,
                                 UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_driver_install(PZEM_UART_NUM, PZEM_BUF_SIZE, PZEM_BUF_SIZE,
                                        0, NULL, 0));
}

static bool pzem_poll(pzem_reading_t *out)
{
    uint8_t req[8] = {0x01, 0x04, 0x00, 0x00, 0x00, 0x0A, 0x0B, 0x70};
    uint8_t resp[25];

    uart_flush_input(PZEM_UART_NUM);
    uart_write_bytes(PZEM_UART_NUM, (const char *)req, sizeof(req));

    int read_len = uart_read_bytes(PZEM_UART_NUM, resp, sizeof(resp), pdMS_TO_TICKS(500));
    if (read_len != 25 || resp[0] != 0x01 || resp[1] != 0x04 || resp[2] != 0x14)
    {
        ESP_LOGW(TAG, "UART read_len=%d (hdr=%02X %02X %02X)",
                 read_len,
                 read_len > 0 ? resp[0] : 0,
                 read_len > 1 ? resp[1] : 0,
                 read_len > 2 ? resp[2] : 0);
        return false;
    }

    uint16_t rx_crc = (uint16_t)resp[23] | ((uint16_t)resp[24] << 8);
    uint16_t calc_crc = modbus_crc16(resp, 23);
    if (rx_crc != calc_crc)
    {
        ESP_LOGW(TAG, "CRC mismatch: got 0x%04X, expected 0x%04X", rx_crc, calc_crc);
        return false;
    }

    uint16_t v_raw = ((uint16_t)resp[3] << 8) | resp[4];
    uint32_t i_raw = (uint32_t)resp[5] | ((uint32_t)resp[6] << 8) |
                     ((uint32_t)resp[7] << 16) | ((uint32_t)resp[8] << 24);
    uint32_t p_raw = (uint32_t)resp[9] | ((uint32_t)resp[10] << 8) |
                     ((uint32_t)resp[11] << 16) | ((uint32_t)resp[12] << 24);
    uint32_t e_raw = (uint32_t)resp[13] | ((uint32_t)resp[14] << 8) |
                     ((uint32_t)resp[15] << 16) | ((uint32_t)resp[16] << 24);
    uint16_t f_raw = ((uint16_t)resp[17] << 8) | resp[18];
    uint16_t pf_raw = ((uint16_t)resp[19] << 8) | resp[20];
    uint16_t al_raw = ((uint16_t)resp[21] << 8) | resp[22];

    out->voltage_v = (float)v_raw / 10.0f;
    out->current_a = (float)i_raw / 1000.0f;
    out->power_w = (float)p_raw / 10.0f;
    out->energy_wh = e_raw;
    out->frequency_hz = (float)f_raw / 10.0f;
    out->pf = (float)pf_raw / 100.0f;
    out->alarm = (al_raw != 0x0000);
    return true;
}

static char classify_load_level(const pzem_reading_t *r)
{
    if (r->alarm || r->power_w >= LOAD_HIGH_MIN_W)
    {
        return 'H';
    }
    if (r->power_w >= LOAD_MED_MIN_W)
    {
        return 'M';
    }
    return 'L';
}

static void set_rgb_color(uint8_t r, uint8_t g, uint8_t b)
{
    gpio_set_level(RGB_R_PIN, r ? 1 : 0);
    gpio_set_level(RGB_G_PIN, g ? 1 : 0);
    gpio_set_level(RGB_B_PIN, b ? 1 : 0);
}

static void update_indicators(const pzem_reading_t *r)
{
    int lit_bars = (int)((r->power_w / POWER_MAX_SCALE_W) * 5.0f + 0.5f);
    if (lit_bars < 0)
        lit_bars = 0;
    if (lit_bars > 5)
        lit_bars = 5;

    for (int i = 0; i < 5; i++)
    {
        gpio_set_level(BAR_PINS[i], (i < lit_bars) ? 1 : 0);
    }

    char level = classify_load_level(r);
    if (level == 'H')
    {
        set_rgb_color(1, 0, 0);
    }
    else if (level == 'M')
    {
        set_rgb_color(0, 0, 1);
    }
    else
    {
        set_rgb_color(0, 1, 0);
    }
}

static void push_wave_sample(float power_w, int step_idx)
{
    float norm = power_w / POWER_MAX_SCALE_W;
    if (norm < 0.0f)
        norm = 0.0f;
    if (norm > 1.0f)
        norm = 1.0f;

    /* Add subtle analog ripple so lifelike fluctuations remain visible */
    float ripple = 0.04f * sinf((float)step_idx * 0.9f);
    float shaped = norm + ripple;
    if (shaped < 0.0f)
        shaped = 0.0f;
    if (shaped > 1.0f)
        shaped = 1.0f;

    uint8_t level = (uint8_t)(shaped * 7.0f + 0.5f);
    if (level > 7)
        level = 7;

    for (int i = 0; i < GRAPH_COLS - 1; i++)
    {
        wave_levels[i] = wave_levels[i + 1];
    }
    wave_levels[GRAPH_COLS - 1] = level;
}

static void build_trace_glyph(uint8_t prev_lvl, uint8_t cur_lvl, uint8_t glyph[8])
{
    memset(glyph, 0x00, 8);

    int y_prev = 7 - (int)prev_lvl;
    int y_cur = 7 - (int)cur_lvl;
    if (y_prev < 0)
        y_prev = 0;
    if (y_prev > 7)
        y_prev = 7;
    if (y_cur < 0)
        y_cur = 0;
    if (y_cur > 7)
        y_cur = 7;

    int y_start = (y_prev < y_cur) ? y_prev : y_cur;
    int y_end = (y_prev > y_cur) ? y_prev : y_cur;

    /* Connect previous and current analog sample with a continuous trace */
    for (int r = y_start; r <= y_end; r++)
    {
        glyph[r] = 0x1E;
    }
    /* Emphasize current sample crest on the right edge of the cell */
    glyph[y_cur] = 0x1F;
    if (y_cur + 1 < 8)
    {
        glyph[y_cur + 1] |= 0x0E;
    }
}

static void render_display(const pzem_reading_t *r)
{
    float total_kwh = (float)r->energy_wh / 1000.0f;
    float est_2h_kwh = (r->power_w / 1000.0f) * 2.0f;
    char level = classify_load_level(r);

    char top_line[32];
    snprintf(top_line, sizeof(top_line), "%.2fkWh 2H:%.2f %c",
             total_kwh, est_2h_kwh, level);
    lcd_print_line(0, top_line);

    /* Program CGRAM slots 0..7 for each column's analog transition */
    for (int i = 0; i < GRAPH_COLS; i++)
    {
        uint8_t prev = (i == 0) ? wave_levels[0] : wave_levels[i - 1];
        uint8_t cur = wave_levels[i];
        uint8_t sig = (uint8_t)((prev << 3) | cur);
        if (last_glyph_slot[i] != sig)
        {
            uint8_t glyph[8];
            build_trace_glyph(prev, cur, glyph);
            lcd_create_char((uint8_t)i, glyph);
            last_glyph_slot[i] = sig;
        }
    }

    char left_bottom[16];
    snprintf(left_bottom, sizeof(left_bottom), "%4.1fHz  ", r->frequency_hz);

    lcd_set_cursor(0, 1);
    for (int i = 0; i < 8; i++)
    {
        lcd_send_byte((uint8_t)left_bottom[i], true);
    }
    for (int i = 0; i < GRAPH_COLS; i++)
    {
        lcd_send_byte((uint8_t)i, true);
    }
}

static void monitor_task(void *pvParameters)
{
    (void)pvParameters;
    int step = 0;

    while (1)
    {
        pzem_reading_t reading = {0};
        if (pzem_poll(&reading))
        {
            push_wave_sample(reading.power_w, step);
            update_indicators(&reading);
            render_display(&reading);
            ESP_LOGI(TAG, "%.1fV | %.3fA | %.1fW | %.2fkWh | 2H:%.2fkWh | %.1fHz | lvl=%c",
                     reading.voltage_v, reading.current_a, reading.power_w,
                     (float)reading.energy_wh / 1000.0f,
                     (reading.power_w / 1000.0f) * 2.0f,
                     reading.frequency_hz, classify_load_level(&reading));
            step++;
        }
        else
        {
            set_rgb_color(0, 0, 0);
            lcd_print_line(0, "PZEM NO REPLY");
            lcd_print_line(1, "CHK UART16/17");
            ESP_LOGW(TAG, "Failed to read valid 25-byte frame from PZEM");
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

void app_main(void)
{
    outputs_init();
    lcd_init();
    uart_pzem_init();

    lcd_print_line(0, "SOCKET MONITOR");
    lcd_print_line(1, "INIT PZEM UART2");
    vTaskDelay(pdMS_TO_TICKS(1000));

    xTaskCreate(monitor_task, "monitor_task", 4096, NULL, 5, NULL);
}