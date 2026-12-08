/* GPIO DATA/CLK link between the two ESP32 cores. */

#include <inttypes.h>
#include <stddef.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "soc/gpio_reg.h"

// Connect GPIO4 to GPIO19 for DATA and GPIO18 to GPIO5 for CLK and ACK.
static const gpio_num_t DATA_OUT = GPIO_NUM_4;
static const gpio_num_t CLK_IN = GPIO_NUM_5;
static const gpio_num_t CLK_OUT = GPIO_NUM_18;
static const gpio_num_t DATA_IN = GPIO_NUM_19;

enum {
    GPIO_LINK_RX = 0,
    GPIO_LINK_TX = 1,
    ACK_WAIT = 0,
    ACK_SEND = 1,

    SHORT_HEADER_BYTES = 1,
    LONG_HEADER_BYTES = 3,
    SHORT_LEN_MAX = 127,
    GPIO_LINK_MAX_PAYLOAD = 2048,
    CRC_BYTES = 1,

    CLOCK_HZ = 1200000,
    BURST_BYTES = 128,
    RX_TASK_STACK_SIZE = 4096,
    LINK_TASK_PRIORITY = 5,
};

static const char *const TAG = "gpio_clk";
static uint32_t ticks_per_us, half_clock;

static void gpio_link_init(void)
{
    const gpio_config_t input_config = {
        .pin_bit_mask = (1ULL << DATA_IN) | (1ULL << CLK_IN),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    const gpio_config_t output_config = {
        .pin_bit_mask = (1ULL << DATA_OUT) | (1ULL << CLK_OUT),
        .mode = GPIO_MODE_OUTPUT,
    };
    ticks_per_us = esp_rom_get_cpu_ticks_per_us();
    half_clock = (ticks_per_us * 1000000 + CLOCK_HZ) / (2 * CLOCK_HZ);
    ESP_ERROR_CHECK(gpio_config(&input_config));
    ESP_ERROR_CHECK(gpio_set_level(DATA_OUT, 1));
    ESP_ERROR_CHECK(gpio_set_level(CLK_OUT, 1));
    ESP_ERROR_CHECK(gpio_config(&output_config));
}

static bool IRAM_ATTR wait_pin(gpio_num_t pin, bool high, uint32_t timeout_us)
{
    uint32_t start = esp_cpu_get_cycle_count();
    uint32_t limit = timeout_us * ticks_per_us;
    do {
        bool pin_high = (REG_READ(GPIO_IN_REG) >> pin) & 1U;
        if (pin_high == high) {
            return true;
        }
    } while ((uint32_t)(esp_cpu_get_cycle_count() - start) < limit);
    return false;
}

// RX drives the clock and samples DATA near the end of the low phase.
static size_t IRAM_ATTR clock_frame(uint8_t *frame, size_t total, bool tx)
{
    const uint32_t half_period = half_clock;
    bool ok = true;
    UBaseType_t irq = portSET_INTERRUPT_MASK_FROM_ISR();
    for (size_t i = 0; i < total && ok; ++i) {
        if (i && i % BURST_BYTES == 0) {
            portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
            if (!tx) {
                esp_rom_delay_us(64);
            }
            irq = portSET_INTERRUPT_MASK_FROM_ISR();
        }
        uint8_t value = tx ? frame[i] : 0;
        for (unsigned bit = 0; bit < 8 && ok; ++bit) {
            if (tx) {
                ok = wait_pin(CLK_IN, false, i % BURST_BYTES == 0 && bit == 0 ? 1000 : 64);
                if (ok) {
                    bool data_high = (value >> bit) & 1U;
                    REG_WRITE(data_high ? GPIO_OUT_W1TS_REG : GPIO_OUT_W1TC_REG, 1U << DATA_OUT);
                    ok = wait_pin(CLK_IN, true, 64);
                }
            } else {
                REG_WRITE(GPIO_OUT_W1TC_REG, 1U << CLK_OUT);
                uint32_t phase_start = esp_cpu_get_cycle_count();
                while (esp_cpu_get_cycle_count() - phase_start < half_period) {}
                uint8_t data_bit = (REG_READ(GPIO_IN_REG) >> DATA_IN) & 1U;
                value |= data_bit << bit;
                REG_WRITE(GPIO_OUT_W1TS_REG, 1U << CLK_OUT);
                phase_start = esp_cpu_get_cycle_count();
                while (esp_cpu_get_cycle_count() - phase_start < half_period) {}
            }
        }
        if (tx) {
            continue;
        }
        frame[i] = value;
        if (i == 0) {
            size_t length = value & SHORT_LEN_MAX;
            total = length ? SHORT_HEADER_BYTES + length + CRC_BYTES : LONG_HEADER_BYTES;
        } else if (i == LONG_HEADER_BYTES - 1 && !(frame[0] & SHORT_LEN_MAX)) {
            size_t length = frame[1] | ((size_t)value << 8);
            ok = length > SHORT_LEN_MAX && length <= GPIO_LINK_MAX_PAYLOAD;
            total = LONG_HEADER_BYTES + length + CRC_BYTES;
        }
    }
    portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
    return ok ? total : 0;
}

// ACK is one low pulse on CLK. Its width identifies the sequence bit.
static bool IRAM_ATTR ack(bool send, uint8_t seq)
{
    unsigned width = seq ? 48 : 24;
    if (send) {
        esp_rom_delay_us(40);
        UBaseType_t irq = portSET_INTERRUPT_MASK_FROM_ISR();
        REG_WRITE(GPIO_OUT_W1TC_REG, 1U << CLK_OUT);
        esp_rom_delay_us(width);
        REG_WRITE(GPIO_OUT_W1TS_REG, 1U << CLK_OUT);
        portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
        return true;
    }
    if (!wait_pin(CLK_IN, false, 6000)) {
        return false;
    }
    uint32_t start = esp_cpu_get_cycle_count();
    return wait_pin(CLK_IN, true, width + 8) &&
           (uint32_t)(esp_cpu_get_cycle_count() - start) >= (width - 8) * ticks_per_us;
}

static void log_payload(const char *tag, const uint8_t *data, size_t length)
{
    enum { BYTES_PER_LINE = 16 };
    static const char digits[] = "0123456789abcdef";

    for (size_t offset = 0; offset < length; offset += BYTES_PER_LINE) {
        size_t count = length - offset;
        if (count > BYTES_PER_LINE) {
            count = BYTES_PER_LINE;
        }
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

// The TX task on Core 0 calls this after setup.
static int gpio_link_write(const void *data, size_t length)
{
    static uint8_t tx_seq;
    static uint8_t frame[LONG_HEADER_BYTES + GPIO_LINK_MAX_PAYLOAD + CRC_BYTES];
    if (!length) {
        return 0;
    }
    if (!data || length > GPIO_LINK_MAX_PAYLOAD) {
        return -1;
    }

    const size_t header = length <= SHORT_LEN_MAX ? SHORT_HEADER_BYTES : LONG_HEADER_BYTES;
    frame[0] = (tx_seq << 7) | (header == SHORT_HEADER_BYTES ? (uint8_t)length : 0);
    if (header == LONG_HEADER_BYTES) {
        frame[1] = (uint8_t)length;
        frame[2] = (uint8_t)(length >> 8);
    }
    memcpy(frame + header, data, length);
    size_t end = header + length;
    frame[end] = esp_rom_crc8_le(0, frame, end);

    int64_t start = esp_timer_get_time();
    bool first_ready = false;
    unsigned retries = 0;
    for (;; ++retries) {
        REG_WRITE(GPIO_OUT_W1TC_REG, 1U << DATA_OUT);
        uint32_t requested = esp_cpu_get_cycle_count();
        if (!retries) {
            first_ready = wait_pin(CLK_IN, false, 80) && wait_pin(CLK_IN, true, 40);
        }
        if (retries || !first_ready) {
            while (esp_cpu_get_cycle_count() - requested < 160 * ticks_per_us) {}
        }
        REG_WRITE(GPIO_OUT_W1TS_REG, 1U << DATA_OUT);
        bool sent = clock_frame(frame, end + CRC_BYTES, GPIO_LINK_TX) != 0;
        REG_WRITE(GPIO_OUT_W1TS_REG, 1U << DATA_OUT);
        if (sent && ack(ACK_WAIT, tx_seq)) {
            break;
        }
        if (retries == 3) {
            ESP_LOGW(TAG, "BENCHMARK WAIT stage=%s first_ready=%u",
                     sent ? "ack" : "data_clk", (unsigned)first_ready);
        }
        vTaskDelay(retries < 3 ? 1 : pdMS_TO_TICKS(50));
    }

    int64_t elapsed = esp_timer_get_time() - start;
    tx_seq ^= 1;
    ESP_LOGI(TAG, "BENCHMARK PASS payload_bytes=%zu elapsed_us=%" PRId64
             ", retries=%u, goodput=%" PRIu64 " B/s, clk_hz=%u", length, elapsed, retries,
             elapsed > 0 ? (uint64_t)length * 1000000 / elapsed : 0, CLOCK_HZ);
    log_payload("gpio_tx", frame + header, length);
    return (int)length;
}

// The returned payload stays valid until the next read.
static size_t gpio_link_read(const uint8_t **payload, unsigned *ack_seq)
{
    static uint8_t frame[LONG_HEADER_BYTES + GPIO_LINK_MAX_PAYLOAD + CRC_BYTES];
    static int last_seq = -1;
    for (;;) {
        gpio_intr_enable(DATA_IN);
        if (REG_READ(GPIO_IN_REG) & (1U << DATA_IN)) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        }
        gpio_intr_disable(DATA_IN);
        ulTaskNotifyTake(pdTRUE, 0);
        if (REG_READ(GPIO_IN_REG) & (1U << DATA_IN)) {
            continue;
        }

        REG_WRITE(GPIO_OUT_W1TC_REG, 1U << CLK_OUT);
        esp_rom_delay_us(12);
        REG_WRITE(GPIO_OUT_W1TS_REG, 1U << CLK_OUT);
        if (!wait_pin(DATA_IN, true, 320)) {
            vTaskDelay(1);
            continue;
        }
        esp_rom_delay_us(24);
        size_t total = clock_frame(frame, SHORT_HEADER_BYTES, GPIO_LINK_RX);
        if (!total) {
            continue;
        }
        size_t end = total - CRC_BYTES;
        if (esp_rom_crc8_le(0, frame, end) != frame[end]) {
            continue;
        }
        int seq = frame[0] >> 7;
        ack(ACK_SEND, seq);
        if (seq == last_seq) {
            continue;
        }
        last_seq = seq;
        const size_t header = (frame[0] & SHORT_LEN_MAX) ? SHORT_HEADER_BYTES : LONG_HEADER_BYTES;
        *payload = frame + header;
        *ack_seq = (unsigned)seq;
        return end - header;
    }
}

static void data_isr(void *task)
{
    BaseType_t wake = pdFALSE;
    vTaskNotifyGiveFromISR(task, &wake);
    if (wake) {
        portYIELD_FROM_ISR();
    }
}

static void rx_task(void *sender)
{
    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    ESP_ERROR_CHECK(gpio_set_intr_type(DATA_IN, GPIO_INTR_NEGEDGE));
    ESP_ERROR_CHECK(gpio_isr_handler_add(DATA_IN, data_isr, xTaskGetCurrentTaskHandle()));
    xTaskNotifyGive(sender);
    for (;;) {
        const uint8_t *data;
        unsigned ack_seq;
        size_t length = gpio_link_read(&data, &ack_seq);
        ESP_LOGI("gpio_rx", "Received %zu byte(s), sent ACK seq=%u", length, ack_seq);
        log_payload("gpio_rx", data, length);
    }
}

void app_main(void)
{
    _Static_assert(CONFIG_ESP_MAIN_TASK_AFFINITY == 0, "TX must run on core 0");
    gpio_link_init();
    vTaskPrioritySet(NULL, LINK_TASK_PRIORITY);
    BaseType_t task_created = xTaskCreatePinnedToCore(rx_task, "gpio_rx", RX_TASK_STACK_SIZE,
                                                    xTaskGetCurrentTaskHandle(), LINK_TASK_PRIORITY, NULL, 1);
    ESP_ERROR_CHECK(task_created == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

    const char *data = "hahaha";
    gpio_link_write(data, strlen(data));
}
