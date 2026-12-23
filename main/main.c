#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "gpio_link.h"

enum { TX_CORE = 0, RX_CORE = 1, TASK_PRIORITY = 5, RX_STACK_SIZE = 4096 };

static void rx_task(void *sender)
{
    static uint8_t data[GPIO_LINK_MAX_PAYLOAD];
    ESP_ERROR_CHECK(gpio_link_driver_install());
    xTaskNotifyGive(sender);

    for (;;) {
        int received = gpio_link_read(data, sizeof(data));
        if (received > 0 && sender) {
            xTaskNotifyGive(sender);
            sender = NULL;
        }
    }
}

void app_main(void)
{
    _Static_assert(CONFIG_ESP_MAIN_TASK_AFFINITY == TX_CORE, "TX must run on core 0");
    static const uint8_t data[] = "Nguyen Van Ninh ninh nguyen van ninh van nguyen ninh nguyen van ninh van nguyen";
    const size_t length = sizeof(data) - 1;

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
        uint64_t goodput = (uint64_t)sent * 8000000ULL / elapsed;
        unsigned retries = gpio_link_get_tx_retries();
        ESP_LOGI("gpio_clk", "BENCHMARK PASS payload_bytes=%d elapsed_us=%" PRId64
                 ", retries=%u, goodput=%" PRIu64 " bit/s",
                 sent, elapsed, retries, goodput);
    }
}
