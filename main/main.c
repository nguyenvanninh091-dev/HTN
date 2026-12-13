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
#include "soc/gpio_struct.h"

// Connect GPIO4 to GPIO19 for DATA and GPIO18 to GPIO5 for CLK and ACK.
static const gpio_num_t DATA_OUT = GPIO_NUM_4;
static const gpio_num_t CLK_IN = GPIO_NUM_5;
static const gpio_num_t CLK_OUT = GPIO_NUM_18;
static const gpio_num_t DATA_IN = GPIO_NUM_19;

enum {
    SHORT_HEADER_BYTES = 1,
    LONG_HEADER_BYTES = 3,
    SHORT_LEN_MAX = 127,
    GPIO_LINK_MAX_PAYLOAD = 2048,
    CRC_BYTES = 1,

    CLEAN_FRAMES_TO_SPEED_UP = 8,
    ACK_FAST_WAIT_US = 8,
    SHORT_ACK_TIMEOUT_US = 64,
    ACK_TIMEOUT_US = 6000,
    ACK_SEQ0_US = 2,
    ACK_SEQ1_US = 4,
    BURST_BYTES = 128,
    RX_TASK_STACK_SIZE = 4096,
    LINK_TASK_PRIORITY = 5,
};

static const char *const TAG = "gpio_clk";
static uint32_t ticks_per_us;
static const uint32_t clock_hz_steps[] = {2400000, 2000000, 1500000, 750000, 375000};
enum { CLOCK_STEPS = sizeof(clock_hz_steps) / sizeof(clock_hz_steps[0]) };
static uint32_t bit_cycles[CLOCK_STEPS];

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
    for (unsigned i = 0; i < CLOCK_STEPS; ++i) {
        uint32_t hz = clock_hz_steps[i];
        bit_cycles[i] = (ticks_per_us * 1000000 + hz) / (2 * hz);
    }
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

// READY stays low until TX releases START. Each subsequent edge requests one bit.
static bool IRAM_ATTR send_frame(const uint8_t *frame, size_t total)
{
    const uint32_t clk_mask = 1U << CLK_IN;
    const uint32_t data_mask = 1U << DATA_OUT;
    REG_WRITE(GPIO_OUT_W1TC_REG, data_mask);
    if (!wait_pin(CLK_IN, false, 320)) {
        REG_WRITE(GPIO_OUT_W1TS_REG, data_mask);
        return false;
    }

    UBaseType_t irq = portSET_INTERRUPT_MASK_FROM_ISR();
    REG_WRITE(GPIO_OUT_W1TS_REG, data_mask);
    if (!wait_pin(CLK_IN, true, 40)) {
        goto timeout;
    }
    for (size_t i = 0; i < total; ++i) {
        if (i && i % BURST_BYTES == 0) {
            portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
            irq = portSET_INTERRUPT_MASK_FROM_ISR();
        }
        uint8_t value = frame[i];
        const uint32_t limit = (i % BURST_BYTES == 0 ? 256 : 64) * ticks_per_us;
        const uint32_t start = esp_cpu_get_cycle_count();
        uint32_t expected = 0;
        for (unsigned bit = 0; bit < 8; ++bit) {
            volatile uint32_t *output = (value & 1U) ? &GPIO.out_w1ts : &GPIO.out_w1tc;
            while ((REG_READ(GPIO_IN_REG) & clk_mask) != expected) {
                if (esp_cpu_get_cycle_count() - start >= limit) {
                    goto timeout;
                }
            }
            *output = data_mask;
            expected ^= clk_mask;
            value >>= 1;
        }
    }
    // Keep the last bit stable until RX starts its ACK or the hold limit expires.
    const unsigned width = (frame[0] & 0x80) ? ACK_SEQ1_US : ACK_SEQ0_US;
    bool ack_started = wait_pin(CLK_IN, false, ACK_FAST_WAIT_US);
    uint32_t pulse_start = esp_cpu_get_cycle_count();
    REG_WRITE(GPIO_OUT_W1TS_REG, data_mask);
    if (!ack_started) {
        // Let interrupts run while RX verifies a long frame.
        portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
        const uint32_t timeout_us = total <= BURST_BYTES ? SHORT_ACK_TIMEOUT_US : ACK_TIMEOUT_US;
        if (!wait_pin(CLK_IN, false, timeout_us - ACK_FAST_WAIT_US)) {
            return false;
        }
        pulse_start = esp_cpu_get_cycle_count();
        irq = portSET_INTERRUPT_MASK_FROM_ISR();
    }
    bool ended = wait_pin(CLK_IN, true, width + 1);
    uint32_t pulse = esp_cpu_get_cycle_count() - pulse_start;
    portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
    const uint32_t target = width * ticks_per_us;
    const uint32_t tolerance = ticks_per_us / 2;
    return ended && pulse >= target - tolerance && pulse <= target + tolerance;

timeout:
    REG_WRITE(GPIO_OUT_W1TS_REG, data_mask);
    portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
    return false;
}

// CLK starts and ends high. RX samples each bit before requesting the next one.
static size_t IRAM_ATTR receive_frame(uint8_t *frame, uint32_t sample_cycles)
{
    size_t total = SHORT_HEADER_BYTES;
    UBaseType_t irq = portSET_INTERRUPT_MASK_FROM_ISR();
    REG_WRITE(GPIO_OUT_W1TC_REG, 1U << CLK_OUT);
    bool started = wait_pin(DATA_IN, true, 320);
    REG_WRITE(GPIO_OUT_W1TS_REG, 1U << CLK_OUT);
    if (!started) {
        portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
        return 0;
    }
    esp_rom_delay_us(1);
    for (size_t i = 0; i < total; ++i) {
        if (i && i % BURST_BYTES == 0) {
            portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
            esp_rom_delay_us(64);
            irq = portSET_INTERRUPT_MASK_FROM_ISR();
        }
        uint32_t value = 0;
        uint32_t sample = 0;
        for (unsigned bit = 0; bit < 8; ++bit) {
            volatile uint32_t *clock = (bit & 1U) ? &GPIO.out_w1ts : &GPIO.out_w1tc;
            *clock = 1U << CLK_OUT;
            // Allow a full setup interval after each CLK write, even after a late edge.
            const uint32_t edge = esp_cpu_get_cycle_count();
            value = (value >> 1) | (((sample >> DATA_IN) & 1U) << 7);
            while ((uint32_t)(esp_cpu_get_cycle_count() - edge) < sample_cycles) {}
            sample = REG_READ(GPIO_IN_REG);
        }
        value = (value >> 1) | (((sample >> DATA_IN) & 1U) << 7);
        frame[i] = value;
        if (i == 0) {
            size_t length = value & SHORT_LEN_MAX;
            total = length ? SHORT_HEADER_BYTES + length + CRC_BYTES : LONG_HEADER_BYTES;
        } else if (i == LONG_HEADER_BYTES - 1 && !(frame[0] & SHORT_LEN_MAX)) {
            size_t length = frame[1] | ((size_t)value << 8);
            if (length <= SHORT_LEN_MAX || length > GPIO_LINK_MAX_PAYLOAD) {
                total = 0;
                break;
            }
            total = LONG_HEADER_BYTES + length + CRC_BYTES;
        }
    }
    portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
    return total;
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
static int IRAM_ATTR gpio_link_write(const void *data, size_t length)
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

    unsigned retries = 0;
    int64_t start = esp_timer_get_time();
    while (!send_frame(frame, end + CRC_BYTES)) {
        ++retries;
        // Retry once while RX is still polling, then yield on persistent errors.
        if (retries == 1) {
            esp_rom_delay_us(32);
        } else {
            if (retries == 4) {
                ESP_LOGW(TAG, "Waiting for link");
            }
            vTaskDelay(retries < 4 ? 1 : pdMS_TO_TICKS(50));
        }
    }
    int64_t elapsed = esp_timer_get_time() - start;
    tx_seq ^= 1;
    uint64_t goodput = elapsed > 0 ? (uint64_t)length * 8000000 / elapsed : 0;
    ESP_LOGI(TAG, "BENCHMARK PASS payload_bytes=%zu elapsed_us=%" PRId64
             ", retries=%u, goodput=%" PRIu64 " bit/s", length, elapsed, retries, goodput);
    log_payload("gpio_tx", frame + header, length);
    return (int)length;
}

// The returned payload stays valid until the next read.
static size_t IRAM_ATTR gpio_link_read(const uint8_t **payload)
{
    static uint8_t frame[LONG_HEADER_BYTES + GPIO_LINK_MAX_PAYLOAD + CRC_BYTES];
    static int last_seq = -1;
    static unsigned speed_index;
    static unsigned clean_frames;
    for (;;) {
        // Poll briefly for the next START, then sleep until the falling edge.
        if (!wait_pin(DATA_IN, false, 1000)) {
            gpio_intr_enable(DATA_IN);
            if (REG_READ(GPIO_IN_REG) & (1U << DATA_IN)) {
                ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            }
            gpio_intr_disable(DATA_IN);
            ulTaskNotifyTake(pdTRUE, 0);
            if (REG_READ(GPIO_IN_REG) & (1U << DATA_IN)) {
                continue;
            }
        }

        size_t total = receive_frame(frame, bit_cycles[speed_index]);
        if (!total || esp_rom_crc8_le(0, frame, total - CRC_BYTES) != frame[total - CRC_BYTES]) {
            clean_frames = 0;
            if (speed_index + 1 < CLOCK_STEPS) {
                ++speed_index;
            }
            // Let TX finish its hold and release DATA before arming the next START.
            if (!wait_pin(DATA_IN, true, 320)) {
                vTaskDelay(1);
            }
            continue;
        }
        int seq = frame[0] >> 7;
        const uint32_t ack_cycles = (seq ? ACK_SEQ1_US : ACK_SEQ0_US) * ticks_per_us;
        UBaseType_t irq = portSET_INTERRUPT_MASK_FROM_ISR();
        uint32_t ack_start = esp_cpu_get_cycle_count();
        REG_WRITE(GPIO_OUT_W1TC_REG, 1U << CLK_OUT);
        while (esp_cpu_get_cycle_count() - ack_start < ack_cycles) {}
        REG_WRITE(GPIO_OUT_W1TS_REG, 1U << CLK_OUT);
        portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
        if (seq == last_seq) {
            continue;
        }
        last_seq = seq;
        ESP_LOGI("gpio_rx", "ACK seq=%d, DDR target_clk_hz=%" PRIu32, seq, clock_hz_steps[speed_index]);
        if (speed_index > 0 && ++clean_frames == CLEAN_FRAMES_TO_SPEED_UP) {
            --speed_index;
            clean_frames = 0;
        }
        const size_t header = (frame[0] & SHORT_LEN_MAX) ? SHORT_HEADER_BYTES : LONG_HEADER_BYTES;
        *payload = frame + header;
        return total - CRC_BYTES - header;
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
    ESP_ERROR_CHECK(gpio_intr_disable(DATA_IN));
    xTaskNotifyGive(sender);
    for (;;) {
        const uint8_t *data;
        size_t length = gpio_link_read(&data);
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
