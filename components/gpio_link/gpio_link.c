#include "gpio_link.h"
#include "gpio_phy.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_attr.h"
#include "esp_rom_crc.h"
#include "esp_rom_sys.h"

static TaskHandle_t receiver;

esp_err_t gpio_link_driver_install(const gpio_link_config_t *config)
{
    if (!config) return ESP_ERR_INVALID_ARG;
    // receiver = null --> chưa khởi tạo
    if (receiver) return ESP_ERR_INVALID_STATE;
    esp_err_t err = gpio_phy_init(config);
    if (err != ESP_OK) return err;
    // lưu rx_task vào receiver
    receiver = xTaskGetCurrentTaskHandle();
    return ESP_OK;
}

int IRAM_ATTR gpio_link_write(const void *data, size_t length)
{
    static uint8_t tx_seq;
    static uint8_t frame[FRAME_SIZE];
    if (!length) return 0;
    if (!receiver || !data || length > GPIO_LINK_MAX_PAYLOAD) return -1;
    const size_t header = length <= SHORT_LEN_MAX ? SHORT_HEADER_BYTES : LONG_HEADER_BYTES;
    frame[0] = (tx_seq << 7) | (header == SHORT_HEADER_BYTES ? (uint8_t)length : 0);
    if (header == LONG_HEADER_BYTES) {
        frame[1] = length % 256;
        frame[2] = length / 256;
    }
    memcpy(frame + header, data, length);
    size_t end = header + length;
    frame[end] = esp_rom_crc8_le(0, frame, end);

    unsigned retries = 0;
    while (!gpio_phy_send(frame, end + CRC_BYTES)) {
        if (++retries == 1) esp_rom_delay_us(32);
        else vTaskDelay(retries < 4 ? 1 : pdMS_TO_TICKS(50));
    }
    tx_seq ^= 1;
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
        size_t total = gpio_phy_receive(frame);
        if (!total || esp_rom_crc8_le(0, frame, total - CRC_BYTES) != frame[total - CRC_BYTES]) {
            gpio_phy_reject();
            continue;
        }

        int seq = frame[0] >> 7;
        gpio_phy_ack(seq != last_seq);
        if (seq == last_seq) continue;  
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
