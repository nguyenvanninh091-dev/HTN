#include <inttypes.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "gpio_link.h"

enum { TX_CORE = 0, RX_CORE = 1, TASK_PRIORITY = 5, RX_STACK_SIZE = 4096 };

static const char *const TAG = "gpio_clk";
static const gpio_link_config_t link_config = {
    .data_out = GPIO_NUM_4,
    .data_in = GPIO_NUM_19,
    .clk_out = GPIO_NUM_18,
    .clk_in = GPIO_NUM_5,
    .clock_hz = {2400000, 2000000, 1500000, 750000, 375000},
    .enable_burst = true,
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
            log_payload("gpio_rx", data, received);
        }
    }
}

static void benchmark_write(const void *data, size_t length)
{
    int sent = gpio_link_write(data, length);
    if (sent <= 0) {
        ESP_LOGE(TAG, "Write failed, payload_bytes=%zu", length);
        return;
    }
    gpio_link_tx_stats_t stats = gpio_link_get_tx_stats();
    uint64_t goodput = stats.elapsed_us > 0 ? (uint64_t)sent * 8000000 / stats.elapsed_us : 0;
    ESP_LOGI(TAG, "BENCHMARK PASS payload_bytes=%d elapsed_us=%" PRId64
             ", retries=%u, goodput=%" PRIu64 " bit/s", sent, stats.elapsed_us, stats.retries, goodput);
    log_payload("gpio_tx", data, sent);
}

void app_main(void)
{
    _Static_assert(CONFIG_ESP_MAIN_TASK_AFFINITY == TX_CORE, "TX must run on core 0");
    vTaskPrioritySet(NULL, TASK_PRIORITY);
    BaseType_t created = xTaskCreatePinnedToCore(rx_task, "gpio_rx", RX_STACK_SIZE,
                                                xTaskGetCurrentTaskHandle(), TASK_PRIORITY, NULL, RX_CORE);
    ESP_ERROR_CHECK(created == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

    const char *data = "Nguyen Van Ninh ninh nguyen van ninh van nguyen ninh nguyen van ninh van nguyen";
    benchmark_write(data, strlen(data));
}
