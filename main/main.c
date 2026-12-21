#include <inttypes.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "gpio_link.h"

enum { TX_CORE = 0, RX_CORE = 1, TASK_PRIORITY = 5, RX_STACK_SIZE = 4096,
       DEMO_BYTES = 508, DEMO_FRAMES = 64 };

static const char *const TAG = "gpio_clk";
static const gpio_link_config_t link_config = {
    .data_out = GPIO_NUM_4,
    .data_in = GPIO_NUM_19,
    .clk_out = GPIO_NUM_18,
    .clk_in = GPIO_NUM_5,
    .clock_hz = {2400000, 2000000, 1500000, 750000, 375000},
    .enable_burst = true,
};

static inline __attribute__((always_inline)) uint8_t demo_byte(unsigned frame, unsigned i)
{
    switch (frame % 8) {
    case 0: return 0x55;
    case 1: return 0xAA;
    case 2: return 0x00;
    case 3: return 0xFF;
    default: return (uint8_t)(frame * 37U + i * 19U);
    }
}

static void __attribute__((optimize("O2"))) rx_task(void *sender)
{
    uint8_t data[DEMO_BYTES];
    ESP_ERROR_CHECK(gpio_link_driver_install(&link_config));
    xTaskNotifyGive(sender);
    for (unsigned run = 1; ; ++run) {
        unsigned mismatches = 0;
        for (unsigned frame = 0; frame < DEMO_FRAMES; ++frame) {
            int received = gpio_link_read(data, sizeof(data));
            if (received != DEMO_BYTES) { ++mismatches; continue; }
            for (unsigned i = 0; i < DEMO_BYTES; ++i)
                if (data[i] != demo_byte(frame, i)) ++mismatches;
        }
        ESP_LOGI("gpio_rx", "RX CHECK %s run=%u frames=%u mismatches=%u",
                 mismatches ? "FAIL" : "PASS", run, DEMO_FRAMES, mismatches);
    }
}

static void __attribute__((optimize("O2"))) benchmark_write(unsigned run)
{
    uint8_t data[DEMO_BYTES];
    unsigned retries = 0, burst_frames = 0;
    int64_t link_us = 0;
    const int64_t start = esp_timer_get_time();
    for (unsigned frame = 0; frame < DEMO_FRAMES; ++frame) {
        for (unsigned i = 0; i < sizeof(data); ++i) data[i] = demo_byte(frame, i);
        int sent = gpio_link_write(data, sizeof(data));
        ESP_ERROR_CHECK(sent == sizeof(data) ? ESP_OK : ESP_FAIL);
        gpio_link_tx_stats_t stats = gpio_link_get_tx_stats();
        link_us += stats.elapsed_us;
        retries += stats.retries;
        burst_frames += stats.used_burst;
    }
    int64_t total_us = esp_timer_get_time() - start;
    uint64_t bytes = DEMO_BYTES * DEMO_FRAMES;
    uint64_t goodput = total_us > 0 ? bytes * 8000000ULL / total_us : 0;
    ESP_LOGI(TAG, "BENCHMARK PASS run=%u payload_bytes=%" PRIu64
             " elapsed_us=%" PRId64 " link_us=%" PRId64 " retries=%u burst_frames=%u ddr_frames=%u goodput=%" PRIu64 " bit/s",
             run, bytes, total_us, link_us, retries, burst_frames, DEMO_FRAMES-burst_frames, goodput);
}

void app_main(void)
{
    _Static_assert(CONFIG_ESP_MAIN_TASK_AFFINITY == TX_CORE, "TX must run on core 0");
    vTaskPrioritySet(NULL, TASK_PRIORITY);
    BaseType_t created = xTaskCreatePinnedToCore(rx_task, "gpio_rx", RX_STACK_SIZE,
                                                xTaskGetCurrentTaskHandle(), TASK_PRIORITY, NULL, RX_CORE);
    ESP_ERROR_CHECK(created == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

    bool burst_ready = gpio_link_calibrate_burst();
    ESP_LOGI(TAG, "Final: %s, %u x %u bytes",
             burst_ready ? "calibrated Burst" : "DDR fallback", DEMO_FRAMES, DEMO_BYTES);
    benchmark_write(1);
}
