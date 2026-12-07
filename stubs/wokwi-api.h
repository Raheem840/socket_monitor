#ifndef WOKWI_API_H
#define WOKWI_API_H

#include <stdint.h>
#include <stdbool.h>

#ifndef _UINT8_T_DECLARED
typedef unsigned char uint8_t;
#define _UINT8_T_DECLARED
#endif

#ifndef _UINT32_T_DECLARED
typedef unsigned int uint32_t;
#define _UINT32_T_DECLARED
#endif

typedef int pin_t;
typedef int uart_dev_t;

enum
{
    INPUT = 0,
    OUTPUT = 1,
};

typedef struct
{
    pin_t rx;
    pin_t tx;
    uint32_t baud_rate;
    void (*rx_data)(void *user_data, uint8_t byte);
    void (*write_done)(void *user_data);
    void *user_data;
} uart_config_t;

pin_t pin_init(const char *name, int mode);
uart_dev_t uart_init(const uart_config_t *config);
void uart_write(uart_dev_t uart, const uint8_t *buffer, uint32_t count);

#endif