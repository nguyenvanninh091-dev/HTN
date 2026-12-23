#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "gpio_link.h"

enum { TX_CORE = 0, RX_CORE = 1, TASK_PRIORITY = 5, TASK_STACK_SIZE = 4096 };

static const gpio_link_config_t link_config = {
    .data_out = GPIO_NUM_4,
    .data_in = GPIO_NUM_19,
    .clk_out = GPIO_NUM_18,
    .clk_in = GPIO_NUM_5,
    .clock_hz = 3000000,
};

static void rx_task(void *sender)
{
    static uint8_t data[GPIO_LINK_MAX_PAYLOAD];
    ESP_ERROR_CHECK(gpio_link_driver_install(&link_config));
    // rtos gửi thông báo đánh thức task đang chờ
    xTaskNotifyGive(sender);

    for (;;) {
        int received = gpio_link_read(data, sizeof(data));
        if (received > 0) {
            ESP_LOGI("RX", "%.*s | clk_target_hz=%" PRIu32,
                     received, (const char *)data, gpio_link_rx_clock_hz());
        }
    }
}

static void tx_task(void *arg)
{
    // data TX
    static const uint8_t data[] = "Nguyen Van Ninh ninh nguyen van ninh van nguyen ninh nguyen van ninh van nguyen";
    const size_t length = sizeof(data) - 1;

    // Chờ RX cài đặt driver.
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    for (;;) {
        ESP_LOGI("TX", "%.*s", (int)length, (const char *)data);
        int64_t start = esp_timer_get_time();
        int sent = gpio_link_write(data, length);
        int64_t elapsed = esp_timer_get_time() - start;
        if (sent > 0 && elapsed > 0) {
            ESP_LOGI("goodput", "%" PRIu64 " bit/s", (uint64_t)sent * 8000000 / elapsed);
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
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
