#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "driver/gpio.h"
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { GPIO_LINK_MAX_PAYLOAD = 2048, GPIO_LINK_CLOCK_STEPS = 5 };

typedef struct {
    gpio_num_t data_out;
    gpio_num_t data_in;
    gpio_num_t clk_out;
    gpio_num_t clk_in;
    uint32_t clock_hz[GPIO_LINK_CLOCK_STEPS];  // DDR targets, fastest first
    bool enable_burst;                         // Up to 508 bytes at 240 MHz
} gpio_link_config_t;

typedef struct {
    int64_t elapsed_us;  // First START through final ACK, including retries
    unsigned retries;
    bool used_burst;  // Mode of the finally acknowledged frame
} gpio_link_tx_stats_t;

/** Install once from the RX task. Its task notification is used for incoming START. */
esp_err_t gpio_link_driver_install(const gpio_link_config_t *config);

/** TX task: scan Burst sampling phases over the physical link. */
bool gpio_link_calibrate_burst(void);

/** Single TX task. Blocks until ACK. Returns byte count or -1 on invalid input. */
int gpio_link_write(const void *data, size_t length);

/** Single RX task. Blocks for data. A short read leaves the remainder for the next call. */
int gpio_link_read(void *data, size_t capacity);

/** Call from TX after a successful non-empty write. */
gpio_link_tx_stats_t gpio_link_get_tx_stats(void);

#ifdef __cplusplus
}
#endif
