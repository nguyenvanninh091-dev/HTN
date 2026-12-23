#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "gpio_link.h"

enum { TX_CORE = 0, RX_CORE = 1, TASK_PRIORITY = 5, RX_STACK_SIZE = 4096 };

static const gpio_link_config_t link_config = {
    .data_out = GPIO_NUM_4,
    .data_in = GPIO_NUM_19,
    .clk_out = GPIO_NUM_18,
    .clk_in = GPIO_NUM_5,
    .clock_hz = 3000000,
};

static void log_payload(const char *tag, const uint8_t *data, size_t length)
{
    enum { BYTES_PER_LINE = 16 };
    static const char digits[] = "0123456789abcdef";
    for (size_t offset = 0; offset < length; offset += BYTES_PER_LINE) {
        size_t count = length - offset;
        if (count > BYTES_PER_LINE) count = BYTES_PER_LINE;
        char hex[3 * BYTES_PER_LINE], ascii[BYTES_PER_LINE + 1];
        for (size_t i = 0; i < count; ++i) {
            uint8_t byte = data[offset + i];
            hex[3 * i] = digits[byte >> 4];
            hex[3 * i + 1] = digits[byte & 0x0f];
            hex[3 * i + 2] = ' ';
            ascii[i] = byte >= ' ' && byte <= '~' ? (char)byte : '.';
        }
        hex[3 * count - 1] = '\0';
        ascii[count] = '\0';
        ESP_LOGI(tag, "%-47s |%s|", hex, ascii);
    }
}

static void rx_task(void *sender)
{
    static uint8_t data[GPIO_LINK_MAX_PAYLOAD];
    ESP_ERROR_CHECK(gpio_link_driver_install(&link_config));
    xTaskNotifyGive(sender);

    for (;;) {
        int received = gpio_link_read(data, sizeof(data));
        if (received > 0) {
            log_payload("RX", data, received);
            if (sender) {
                xTaskNotifyGive(sender);
                sender = NULL;
            }
        }
    }
}

void app_main(void)
{
    _Static_assert(CONFIG_ESP_MAIN_TASK_AFFINITY == TX_CORE, "TX must run on core 0");
    static const uint8_t data[] = "Nguyen Van Ninh ninh nguyen van ninh van nguyen ninh nguyen van ninh van nguyen";
    const size_t length = sizeof(data) - 1;
    log_payload("TX", data, length);

    vTaskPrioritySet(NULL, TASK_PRIORITY);
    BaseType_t created = xTaskCreatePinnedToCore(rx_task, "gpio_rx", RX_STACK_SIZE,
                                                xTaskGetCurrentTaskHandle(), TASK_PRIORITY, NULL, RX_CORE);
    ESP_ERROR_CHECK(created == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

    int64_t start = esp_timer_get_time();
    int sent = gpio_link_write(data, length);
    int64_t elapsed = esp_timer_get_time() - start;
    if (sent > 0 && elapsed > 0) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        ESP_LOGI("goodput", "%" PRIu64 " bit/s", (uint64_t)sent * 8000000 / elapsed);
    }
}
