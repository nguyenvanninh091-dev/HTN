#include <inttypes.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "gpio_link.h"

#define BENCHMARK_MODE 1  // 0: gửi bình thường, 1: đo goodput

enum { TX_CORE = 0, RX_CORE = 1, TASK_PRIORITY = 5, TASK_STACK_SIZE = 4096 };

static const gpio_link_config_t link_config = {
    .data_out = GPIO_NUM_4,
    .data_in = GPIO_NUM_18,
    .clk_out = GPIO_NUM_2,
    .clk_in = GPIO_NUM_5,
    .clock_hz = 3000000,
};

#if !BENCHMARK_MODE

static void rx_task(void *sender)
{
    static uint8_t data[GPIO_LINK_MAX_PAYLOAD];
    ESP_ERROR_CHECK(gpio_link_driver_install(&link_config));
    // rtos gửi thông báo đánh thức task đang chờ
    xTaskNotifyGive(sender);

    for (;;) {
        int received = gpio_link_read(data, sizeof(data));
        if (received > 0) {
            ESP_LOGI("RX", "Nhận %d byte: \"%.*s\" | clk_target_hz=%" PRIu32,
                     received, received, (const char *)data, gpio_link_rx_clock_hz());
        }
    }
}

static void tx_task(void *arg)
{
    // data TX
    static const uint8_t data[] = "Nguyen";
    const size_t length = sizeof(data) - 1;

    // Chờ RX cài đặt driver.
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    for (;;) {
        ESP_LOGI("TX", "Gửi %zu byte: \"%s\"", length, (const char *)data);
        int sent = gpio_link_write(data, length);
        uint32_t ns = gpio_link_header_ack_ns();
        if (sent > 0 && ns > 0) {
            ESP_LOGI("goodput", "header_to_ack_ns=%" PRIu32 " goodput=%" PRIu64 " bit/s",
                     ns, (uint64_t)sent * 8000000000ULL / ns);
        }
        vTaskDelay(pdMS_TO_TICKS(500));
    }
}

#else

#define BENCH_ROUNDS 6
#define BENCH_FRAMES 1000
#define BENCH_BYTES 128

static gpio_link_clock_stats_t clk;
static unsigned mismatches;

static void set_frame_id(uint8_t *data, unsigned id)
{
    data[0] = (uint8_t)id;
    data[1] = (uint8_t)(id >> 8);
}

static void rx_task(void *sender)
{
    static uint8_t data[GPIO_LINK_MAX_PAYLOAD];
    static uint8_t expected[BENCH_BYTES];
    for (size_t i = 2; i < sizeof(expected); ++i) expected[i] = (uint8_t)i;
    ESP_ERROR_CHECK(gpio_link_driver_install(&link_config));
    xTaskNotifyGive(sender);

    for (int round = 0; round < BENCH_ROUNDS; ++round) {
        unsigned errors = 0;
        for (int i = 0; i < BENCH_FRAMES; ++i) {
            int received = gpio_link_read(data, sizeof(data));
            set_frame_id(expected, round * BENCH_FRAMES + i);
            if (received != BENCH_BYTES || memcmp(data, expected, BENCH_BYTES) != 0) {
                ++errors;
            }
        }
        mismatches = errors;
        clk = gpio_link_take_clock_stats();
        xTaskNotifyGive(sender);
    }
    for (;;) gpio_link_read(data, sizeof(data));
}

static void tx_task(void *arg)
{
    static uint8_t data[BENCH_BYTES];
    for (size_t i = 2; i < sizeof(data); ++i) data[i] = (uint8_t)i;

    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    for (int round = 1; round <= BENCH_ROUNDS; ++round) {
        uint64_t header_ack_ns = 0;
        for (int i = 0; i < BENCH_FRAMES; ++i) {
            set_frame_id(data, (round - 1) * BENCH_FRAMES + i);
            if (gpio_link_write(data, sizeof(data)) != BENCH_BYTES) {
                ESP_LOGE("bench", "FAIL round=%d write failed at frame=%d", round, i);
                vTaskDelete(NULL);
                return;
            }
            header_ack_ns += gpio_link_header_ack_ns();
        }
        if (!ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000))) {
            ESP_LOGE("bench", "FAIL round=%d RX timeout", round);
            vTaskSuspend(NULL);
        }
        unsigned matched = BENCH_FRAMES - mismatches;
        uint64_t goodput = 8000000000ULL * matched * sizeof(data) / header_ack_ns;
        ESP_LOGI("bench", "%s round=%d frames=%d matched=%u mismatches=%u bytes/frame=%d "
                 "total_header_to_ack_ns=%" PRIu64 " goodput=%" PRIu64 " bit/s",
                 mismatches ? "FAIL" : "PASS", round, BENCH_FRAMES, matched, mismatches,
                 BENCH_BYTES, header_ack_ns, goodput);
        ESP_LOGI("bench", "clk_target_hz first=%" PRIu32 " last=%" PRIu32 " down=%u",
                 clk.first, clk.last, clk.down);
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    vTaskDelete(NULL);
}

#endif

void app_main(void)
{
    TaskHandle_t tx_handle = NULL;

    xTaskCreatePinnedToCore(tx_task, "gpio_tx", TASK_STACK_SIZE,
                            NULL, TASK_PRIORITY, &tx_handle, TX_CORE);

    xTaskCreatePinnedToCore(rx_task, "gpio_rx", TASK_STACK_SIZE,
                            tx_handle, TASK_PRIORITY, NULL, RX_CORE);
}
