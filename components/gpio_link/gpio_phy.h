#pragma once

#include <stdbool.h>
#include "gpio_link.h"

// Wire format shared by the frame builder and the GPIO receiver.
enum {
    SHORT_LEN_MAX = 127, FAST_MAX_PAYLOAD = 16,
    SHORT_HEADER_BYTES = 1, LONG_HEADER_BYTES = 3, CRC_BYTES = 1,
    FRAME_SIZE = LONG_HEADER_BYTES + GPIO_LINK_MAX_PAYLOAD + CRC_BYTES,
    CLEAN_FRAMES_TO_SPEED_UP = 8,
};

esp_err_t gpio_phy_init(const gpio_link_config_t *config);
bool gpio_phy_send(const uint8_t *frame, size_t total, bool fast);

// RX must supply FRAME_SIZE bytes. A zero result indicates a framing error.
size_t gpio_phy_receive(uint8_t *frame, bool *fast);
void gpio_phy_reject(bool fast);
void gpio_phy_ack(unsigned seq, bool fast, bool duplicate);
