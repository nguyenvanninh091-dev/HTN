#include "gpio_link.h"
#include "gpio_phy.h"

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_attr.h"
#include "esp_rom_crc.h"
#include "esp_rom_sys.h"

static TaskHandle_t receiver;
static unsigned last_tx_retries;  // Written and read only by the TX task.

esp_err_t gpio_link_driver_install(void)
{
    if (receiver) return ESP_ERR_INVALID_STATE;
    esp_err_t err = gpio_phy_init();
    if (err != ESP_OK) return err;
    receiver = xTaskGetCurrentTaskHandle();
    return ESP_OK;
}

unsigned gpio_link_get_tx_retries(void)
{
    return last_tx_retries;
}

int IRAM_ATTR gpio_link_write(const void *data, size_t length)
{
    static uint8_t tx_seq;
    static uint8_t frame[FRAME_SIZE];
    if (!length) return 0;
    if (!receiver || !data || length > GPIO_LINK_MAX_PAYLOAD) return -1;
    frame[0] = tx_seq << 7;
    frame[1] = (uint8_t)length;
    frame[2] = (uint8_t)(length >> 8);
    memcpy(frame + HEADER_BYTES, data, length);
    size_t end = HEADER_BYTES + length;
    frame[end] = esp_rom_crc8_le(0, frame, end);

    unsigned retries = 0;
    while (!gpio_phy_send(frame, end + CRC_BYTES)) {
        ++retries;
        vTaskDelay(1);
    }
    last_tx_retries = retries;
    tx_seq ^= 1;
    return (int)length;
}

int IRAM_ATTR gpio_link_read(void *data, size_t capacity)
{
    static uint8_t frame[FRAME_SIZE];
    static int last_seq = -1;
    if (!capacity) return 0;
    if (!data || capacity < GPIO_LINK_MAX_PAYLOAD ||
        receiver != xTaskGetCurrentTaskHandle()) return -1;

    for (;;) {
        size_t total = gpio_phy_receive(frame);
        if (!total || esp_rom_crc8_le(0, frame, total - CRC_BYTES) != frame[total - CRC_BYTES]) {
            gpio_phy_reject();
            continue;
        }

        int seq = frame[0] >> 7;
        bool new_frame = seq != last_seq;
        gpio_phy_ack(seq, new_frame);
        if (!new_frame) continue;
        last_seq = seq;
        size_t length = total - HEADER_BYTES - CRC_BYTES;
        memcpy(data, frame + HEADER_BYTES, length);
        return (int)length;
    }
}
