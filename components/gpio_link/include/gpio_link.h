#ifndef GPIO_LINK_H
#define GPIO_LINK_H

#include <stddef.h>
#include <stdint.h>
#include "driver/gpio.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { GPIO_LINK_MAX_PAYLOAD = 2048 };

typedef struct {
    gpio_num_t data_out;
    gpio_num_t data_in;
    gpio_num_t clk_out;
    gpio_num_t clk_in;
    uint32_t clock_hz;  // Initial and maximum DDR target, 2 to 3 MHz.
} gpio_link_config_t;

/** Install once from the RX task. Its task notification is used for incoming START. */
esp_err_t gpio_link_driver_install(const gpio_link_config_t *config);

/** Single TX task. Blocks until ACK. Returns byte count or -1 on invalid input. */
int gpio_link_write(const void *data, size_t length);

/** TX only. First header clock edge through ACK end of the last successful attempt. */
uint32_t gpio_link_header_ack_ns(void);

/** Single RX task. Blocks for data. A short read leaves the remainder for the next call. */
int gpio_link_read(void *data, size_t capacity);

/** RX task only. Configured clock target for the last received frame, not measured frequency. */
uint32_t gpio_link_rx_clock_hz(void);

typedef struct {
    uint32_t first, last;
    unsigned down;
} gpio_link_clock_stats_t;

/** RX only. Return target Hz and changes since the previous call or install.
 *  The next interval starts at the current target. Adaptation is unchanged. */
gpio_link_clock_stats_t gpio_link_take_clock_stats(void);

#ifdef __cplusplus
}
#endif

#endif // GPIO_LINK_H
