#ifndef GPIO_LINK_PHY_H
#define GPIO_LINK_PHY_H

#include <stdbool.h>
#include "gpio_link.h"

// Wire format shared by the frame builder and the GPIO receiver.
enum {
    SHORT_LEN_MAX = 127,
    SHORT_HEADER_BYTES = 1, LONG_HEADER_BYTES = 3, CRC_BYTES = 1,
    FRAME_SIZE = LONG_HEADER_BYTES + GPIO_LINK_MAX_PAYLOAD + CRC_BYTES,
};

esp_err_t gpio_phy_init(const gpio_link_config_t *config);
bool gpio_phy_send(const uint8_t *frame, size_t total);

// RX must supply FRAME_SIZE bytes. Zero indicates an invalid frame.
size_t gpio_phy_receive(uint8_t *frame);
void gpio_phy_reject(void);
void gpio_phy_ack(unsigned seq, bool new_frame);

#endif // GPIO_LINK_PHY_H
