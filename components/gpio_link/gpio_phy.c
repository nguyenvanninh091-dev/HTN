#include "gpio_phy.h"

#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_rom_sys.h"
#include "soc/gpio_reg.h"
#include "soc/gpio_struct.h"

enum {
    ACK_TIMEOUT_US = 16, ACK_WIDTH_US = 2,
    CLOCK_MIN_HZ = 2000000, CLOCK_MAX_HZ = 3000000,
    CLOCK_STEP_HZ = 50000,
};

static uint32_t ticks_per_us;
static gpio_link_config_t pins;
static uint32_t sample_cycles;
static uint32_t target_hz, last_rx_hz;
static uint32_t header_ack_cycles;
static gpio_link_clock_stats_t stats;

gpio_link_clock_stats_t gpio_link_take_clock_stats(void)
{
    stats.last = target_hz;
    gpio_link_clock_stats_t result = stats;
    stats = (gpio_link_clock_stats_t){ .first = target_hz };
    return result;
}

// số chu kỳ chờ
static void set_clock(uint32_t hz)
{
    target_hz = hz;
    sample_cycles = (ticks_per_us * 1000000 + hz) / (2 * hz);
}

// lấy clock hiện tại
uint32_t gpio_link_rx_clock_hz(void)
{
    return last_rx_hz;
}

static bool IRAM_ATTR wait_pin(gpio_num_t pin, bool high, uint32_t timeout_us)
{
    uint32_t start = esp_cpu_get_cycle_count();
    uint32_t limit = timeout_us * ticks_per_us;
    do {
        bool pin_high = (REG_READ(GPIO_IN_REG) >> pin) & 1U;
        if (pin_high == high) return true;
    } while ((uint32_t)(esp_cpu_get_cycle_count() - start) < limit);
    return false;
}

uint32_t gpio_link_header_ack_ns(void)
{
    if (!ticks_per_us) return 0;
    return ((uint64_t)header_ack_cycles * 1000 + ticks_per_us / 2) / ticks_per_us;
}

bool IRAM_ATTR gpio_phy_send(const uint8_t *frame, size_t total)
{
    const uint32_t clk_mask = 1U << pins.clk_in, data_mask = 1U << pins.data_out;
    REG_WRITE(GPIO_OUT_W1TC_REG, data_mask);
    // nếu clk ko kéo xuống 0 thì ko nhận bit START
    if (!wait_pin(pins.clk_in, false, 320)) {
        REG_WRITE(GPIO_OUT_W1TS_REG, data_mask);
        return false;
    }

    // che ngắt
    UBaseType_t irq = portSET_INTERRUPT_MASK_FROM_ISR();
    // đưa data lên 1 --> xác nhận START
    REG_WRITE(GPIO_OUT_W1TS_REG, data_mask);
    if (!wait_pin(pins.clk_in, true, 40)) goto timeout;
    // Cạnh xuống đầu tiên sau READY yêu cầu bit 0 của header.
    volatile uint32_t *first = (frame[0] & 1U) ? &GPIO.out_w1ts : &GPIO.out_w1tc;
    const uint32_t ready = esp_cpu_get_cycle_count();
    const uint32_t first_limit = 256 * ticks_per_us;
    while (REG_READ(GPIO_IN_REG) & clk_mask) {
        if (esp_cpu_get_cycle_count() - ready >= first_limit) goto timeout;
    }
    uint32_t header_start = esp_cpu_get_cycle_count();
    *first = data_mask;
    for (size_t i = 0; i < total; ++i) {
        unsigned bit = i == 0 ? 1 : 0;
        uint8_t value = frame[i] >> bit;
        const uint32_t limit = (i == 0 ? 256 : 64) * ticks_per_us;
        const uint32_t start = i == 0 ? ready : esp_cpu_get_cycle_count();
        uint32_t expected = i == 0 ? clk_mask : 0;
        for (; bit < 8; ++bit) {
            volatile uint32_t *output = (value & 1U) ? &GPIO.out_w1ts : &GPIO.out_w1tc;
            while ((REG_READ(GPIO_IN_REG) & clk_mask) != expected) {
                if (esp_cpu_get_cycle_count() - start >= limit) goto timeout;
            }

            // xuất bit ra gpio 4
            *output = data_mask;
            expected ^= clk_mask;
            // truyền LSB first
            value >>= 1;
        }
    }

    if (!wait_pin(pins.clk_in, false, ACK_TIMEOUT_US)) goto timeout;
    uint32_t pulse_start = esp_cpu_get_cycle_count();
    REG_WRITE(GPIO_OUT_W1TS_REG, data_mask);
    if (!wait_pin(pins.clk_in, true, ACK_WIDTH_US + 1)) goto timeout;
    uint32_t ack_end = esp_cpu_get_cycle_count();
    int pulse = ack_end - pulse_start;
    portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);

    // ACK hợp lệ khi độ rộng sai lệch tối đa 0,5 µs.
    int target = ACK_WIDTH_US * ticks_per_us;
    if (abs(pulse - target) > (int)ticks_per_us / 2) return false;
    header_ack_cycles = ack_end - header_start;
    return true;

timeout:
    REG_WRITE(GPIO_OUT_W1TS_REG, data_mask);
    portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
    return false;
}

static size_t IRAM_ATTR receive_frame(uint8_t *frame, uint32_t delay_cycles)
{
    const uint32_t clock_mask = 1U << pins.clk_out;
    const unsigned input = pins.data_in;
    size_t total = SHORT_HEADER_BYTES;
    UBaseType_t irq = portSET_INTERRUPT_MASK_FROM_ISR();
    // bắt tay ready giữa tx rx
    REG_WRITE(GPIO_OUT_W1TC_REG, clock_mask);
    bool started = wait_pin(input, true, 320);
    REG_WRITE(GPIO_OUT_W1TS_REG, clock_mask);
    if (!started) {
        portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
        return 0;
    }

    esp_rom_delay_us(1);

    // payload
    for (size_t i = 0; i < total; ++i) {
        uint32_t value = 0, sample = 0;
        unsigned bit = 0;
        do {
            volatile uint32_t *clock = (bit & 1U) ? &GPIO.out_w1ts : &GPIO.out_w1tc;
            *clock = clock_mask;

            const uint32_t edge = esp_cpu_get_cycle_count();
            // đọc giá trị chân input rồi lưu vào bit thứ 7
            value = (value >> 1) | (((sample >> input) & 1U) << 7);
            while ((uint32_t)(esp_cpu_get_cycle_count() - edge) < delay_cycles) {}
            sample = REG_READ(GPIO_IN_REG);

        } while (++bit < 8);
        // lưu nốt bit 7 (MSB) vào value
        value = (value >> 1) | (((sample >> input) & 1U) << 7);
        frame[i] = value;
        if (i == 0) {
            size_t length = value & SHORT_LEN_MAX;
            // nếu byte dầu là = x0000000 --> Long header
            total = length ? SHORT_HEADER_BYTES + length + CRC_BYTES : LONG_HEADER_BYTES;
        } else if (i == LONG_HEADER_BYTES - 1 && !(frame[0] & SHORT_LEN_MAX)) {
            size_t length = frame[1] + frame[2] * 256;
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

static void data_isr(void *task)
{
    BaseType_t wake = pdFALSE;
    vTaskNotifyGiveFromISR(task, &wake);
    if (wake) portYIELD_FROM_ISR();
}

// khởi tạo gpio , cấu hình ngắt phát hiện START
esp_err_t gpio_phy_init(const gpio_link_config_t *config)
{
    const gpio_num_t gpios[] = {config->data_out, config->clk_out, config->data_in, config->clk_in};
    uint32_t used = 0;
    for (unsigned i = 0; i < 4; ++i) {
        gpio_num_t pin = gpios[i];
        if ((unsigned)pin >= 32 || !GPIO_IS_VALID_GPIO(pin) || (used & (1U << pin))) {
            return ESP_ERR_INVALID_ARG;
        }
        used |= 1U << pin;
    }

    uint32_t hz = config->clock_hz;
    if (hz < CLOCK_MIN_HZ || hz > CLOCK_MAX_HZ) return ESP_ERR_INVALID_ARG;
    ticks_per_us = esp_rom_get_cpu_ticks_per_us();
    set_clock(hz);
    stats = (gpio_link_clock_stats_t){ .first = hz };

    pins = *config;
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << pins.data_in) | (1ULL << pins.clk_in),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    esp_err_t err = gpio_config(&io);
    if (err != ESP_OK) return err;
    REG_WRITE(GPIO_OUT_W1TS_REG, (1U << pins.data_out) | (1U << pins.clk_out));
    io.pin_bit_mask = (1ULL << pins.data_out) | (1ULL << pins.clk_out);
    io.mode = GPIO_MODE_OUTPUT;
    io.pull_up_en = GPIO_PULLUP_DISABLE;
    err = gpio_config(&io);
    if (err != ESP_OK) return err;

    err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    err = gpio_set_intr_type(pins.data_in, GPIO_INTR_NEGEDGE);
    if (err != ESP_OK) return err;
    err = gpio_isr_handler_add(pins.data_in, data_isr, xTaskGetCurrentTaskHandle());
    if (err != ESP_OK) return err;
    return gpio_intr_disable(pins.data_in);
}

// Chờ START bằng thăm dò, sau 1 ms chuyển sang ngắt GPIO.
size_t IRAM_ATTR gpio_phy_receive(uint8_t *frame)
{
    for (;;) {
        if (wait_pin(pins.data_in, false, 1000)) break;
        gpio_intr_enable(pins.data_in);
        if (REG_READ(GPIO_IN_REG) & (1U << pins.data_in)) ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        gpio_intr_disable(pins.data_in);
        ulTaskNotifyTake(pdTRUE, 0);
        if (!(REG_READ(GPIO_IN_REG) & (1U << pins.data_in))) break;
    }
    return receive_frame(frame, sample_cycles);
}

void gpio_phy_reject(void)
{
    if (target_hz > CLOCK_MIN_HZ) {
        uint32_t next = target_hz - CLOCK_STEP_HZ;
        set_clock(next > CLOCK_MIN_HZ ? next : CLOCK_MIN_HZ);
        ++stats.down;
    }
    if (!wait_pin(pins.data_in, true, 320)) vTaskDelay(1);
}

void IRAM_ATTR gpio_phy_ack(bool new_frame)
{
    const uint32_t ack_cycles = ACK_WIDTH_US * ticks_per_us;
    UBaseType_t irq = portSET_INTERRUPT_MASK_FROM_ISR();
    uint32_t ack_start = esp_cpu_get_cycle_count();
    // ckeos clk xuống low
    REG_WRITE(GPIO_OUT_W1TC_REG, 1U << pins.clk_out);
    while (esp_cpu_get_cycle_count() - ack_start < ack_cycles) {}
    // kéo clk lên high
    REG_WRITE(GPIO_OUT_W1TS_REG, 1U << pins.clk_out);
    portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
    if (new_frame) {
        last_rx_hz = target_hz;
        if (target_hz < pins.clock_hz) {
            uint32_t next = target_hz + CLOCK_STEP_HZ;
            set_clock(next < pins.clock_hz ? next : pins.clock_hz);
        }
    }
}
