#pragma once

#include <stdbool.h>
#include "gpio_link.h"

// Wire format shared by the frame builder and the GPIO receiver.
enum {
    SHORT_LEN_MAX = 127, FAST_MAX_PAYLOAD = 508,
    BURST_SCAN_BYTES = 16,
    // Four 128-byte blocks plus their bounded handshakes. Allow RX
    // to abandon a damaged frame before a new application START.
    BURST_RETRY_GAP_US = 3500,
    SHORT_HEADER_BYTES = 1, LONG_HEADER_BYTES = 3, CRC_BYTES = 1,
    FRAME_SIZE = LONG_HEADER_BYTES + GPIO_LINK_MAX_PAYLOAD + CRC_BYTES,
    CLEAN_FRAMES_TO_SPEED_UP = 8,
    BURST_PHASE_MIN = -96, BURST_PHASE_MAX = 64, BURST_PHASE_STEP = 2,
    BURST_PERIOD_MIN = 20, BURST_PERIOD_MAX = 52, BURST_GAP_MAX = 48,
    BURST_CONTROL_BYTES = 8, // [seq|0, 0, 0, command, phase code, period, gap, CRC8]

};

esp_err_t gpio_phy_init(const gpio_link_config_t *config);
bool gpio_phy_send(const uint8_t *frame, size_t total, bool fast);

// RX must supply FRAME_SIZE bytes. A zero result indicates a framing error.
size_t gpio_phy_receive(uint8_t *frame, bool *fast);
void gpio_phy_reject(bool fast);
void gpio_phy_ack(unsigned seq, bool fast, bool duplicate);

// These functions are called exclusively by the corresponding TX/RX task.
void gpio_phy_set_tx_timing(unsigned period, unsigned gap);
void gpio_phy_set_rx_timing(int phase, size_t training_length, unsigned period, unsigned gap);
bool gpio_phy_tx_late(void);
bool gpio_phy_tx_ack_timeout(void);
bool gpio_phy_tx_ack_width(void);
bool gpio_phy_rx_late(void);
uint32_t gpio_phy_gpio_read_cycles(void);
uint32_t gpio_phy_gpio_write_cycles(void);
