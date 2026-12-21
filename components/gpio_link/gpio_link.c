#include "gpio_link.h"
#include "gpio_phy.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"

static TaskHandle_t receiver;
static bool burst_supported;
static gpio_link_tx_stats_t last_tx;

esp_err_t gpio_link_driver_install(const gpio_link_config_t *config)
{
    if (!config) return ESP_ERR_INVALID_ARG;
    if (receiver) return ESP_ERR_INVALID_STATE;
    esp_err_t err = gpio_phy_init(config);
    if (err != ESP_OK) return err;
    burst_supported = config->enable_burst && esp_rom_get_cpu_ticks_per_us() == 240;
    receiver = xTaskGetCurrentTaskHandle();
    return ESP_OK;
}

gpio_link_tx_stats_t gpio_link_get_tx_stats(void)
{
    return last_tx;
}

int IRAM_ATTR gpio_link_write(const void *data, size_t length)
{
    static uint8_t tx_seq;
    static unsigned burst_cooldown;
    static uint8_t frame[FRAME_SIZE];
    if (!length) return 0;
    if (!receiver || !data || length > GPIO_LINK_MAX_PAYLOAD) return -1;
    const size_t header = length <= SHORT_LEN_MAX ? SHORT_HEADER_BYTES : LONG_HEADER_BYTES;
    frame[0] = (tx_seq << 7) | (header == SHORT_HEADER_BYTES ? (uint8_t)length : 0);
    if (header == LONG_HEADER_BYTES) {
        frame[1] = (uint8_t)length;
        frame[2] = (uint8_t)(length >> 8);
    }
    memcpy(frame + header, data, length);
    size_t end = header + length;
    frame[end] = esp_rom_crc8_le(0, frame, end);

    unsigned retries = 0;
    int64_t start = esp_timer_get_time();
    const bool fast = burst_supported && length <= FAST_MAX_PAYLOAD && !burst_cooldown;
    while (!gpio_phy_send(frame, end + CRC_BYTES, fast && retries == 0)) {
        ++retries;
        if (retries == 1) {
            esp_rom_delay_us(32);
        } else {
            if (retries == 4) ESP_LOGW("gpio_link", "Waiting for link");
            vTaskDelay(retries < 4 ? 1 : pdMS_TO_TICKS(50));
        }
    }
    int64_t elapsed = esp_timer_get_time() - start;
    if (retries && (burst_cooldown || fast)) burst_cooldown = CLEAN_FRAMES_TO_SPEED_UP;
    else if (burst_cooldown) --burst_cooldown;
    tx_seq ^= 1;
    last_tx = (gpio_link_tx_stats_t){.elapsed_us = elapsed, .retries = retries};
    return (int)length;
}

int IRAM_ATTR gpio_link_read(void *data, size_t capacity)
{
    static uint8_t frame[FRAME_SIZE];
    static int last_seq = -1;
    static size_t offset, remaining;
    if (!capacity) return 0;
    if (!data || receiver != xTaskGetCurrentTaskHandle()) return -1;

    while (!remaining) {
        bool fast;
        size_t total = gpio_phy_receive(frame, &fast);
        if (!total || esp_rom_crc8_le(0, frame, total - CRC_BYTES) != frame[total - CRC_BYTES]) {
            gpio_phy_reject(fast);
            continue;
        }

        int seq = frame[0] >> 7;
        bool duplicate = seq == last_seq;
        gpio_phy_ack(seq, fast, duplicate);
        if (duplicate) continue;

        last_seq = seq;
        offset = (frame[0] & SHORT_LEN_MAX) ? SHORT_HEADER_BYTES : LONG_HEADER_BYTES;
        remaining = total - offset - CRC_BYTES;
    }
    size_t count = remaining < capacity ? remaining : capacity;
    memcpy(data, frame + offset, count);
    offset += count;
    remaining -= count;
    return (int)count;
}
