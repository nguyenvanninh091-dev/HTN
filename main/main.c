#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "gpio_link.h"

enum { TX_CORE = 0, RX_CORE = 1, TASK_PRIORITY = 5, TASK_STACK_SIZE = 4096 };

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

static void tx_task(void *arg)
{
    (void)arg;
    static const uint8_t data[] = "Nguyen Van Ninh ninh nguyen van ninh van nguyen ninh nguyen van ninh van nguyen";
    const size_t length = sizeof(data) - 1;

    // Wait until RX has installed the driver.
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
    vTaskDelete(NULL);
}

void app_main(void)
{
    TaskHandle_t tx_handle;
    BaseType_t created = xTaskCreatePinnedToCore(tx_task, "gpio_tx", TASK_STACK_SIZE,
                                                NULL, TASK_PRIORITY, &tx_handle, TX_CORE);
    ESP_ERROR_CHECK(created == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);

    created = xTaskCreatePinnedToCore(rx_task, "gpio_rx", TASK_STACK_SIZE,
                                      tx_handle, TASK_PRIORITY, NULL, RX_CORE);
    ESP_ERROR_CHECK(created == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
}
