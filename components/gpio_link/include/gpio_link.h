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

/** Install once from the RX task. */
esp_err_t gpio_link_driver_install(void);

/** Single TX task. Blocks until ACK. Returns byte count or -1 on invalid input. */
int gpio_link_write(const void *data, size_t length);

/** TX only. Retransmission count of the last successful non-empty write. */
unsigned gpio_link_get_tx_retries(void);

/** Single RX task. Blocks for data. Buffer must hold GPIO_LINK_MAX_PAYLOAD bytes. */
int gpio_link_read(void *data, size_t capacity);

#ifdef __cplusplus
}
#endif

#endif // GPIO_LINK_H
