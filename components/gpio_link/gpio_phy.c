#include "gpio_phy.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_cpu.h"
#include "esp_rom_sys.h"
#include "soc/gpio_reg.h"
#include "soc/gpio_struct.h"

enum {
    FAST_FRAME_SIZE = SHORT_HEADER_BYTES + FAST_MAX_PAYLOAD + CRC_BYTES,
    SYNC_CYCLES = 120, BIT_CYCLES = 52, BYTE_GAP_CYCLES = 48, HEADER_GAP_CYCLES = 160,
    BURST_LIMIT_CYCLES = SYNC_CYCLES + HEADER_GAP_CYCLES + FAST_FRAME_SIZE * (8 * BIT_CYCLES + BYTE_GAP_CYCLES),
    ACK_FAST_WAIT_US = 8, SHORT_ACK_TIMEOUT_US = 64, ACK_TIMEOUT_US = 6000,
    ACK_SEQ0_US = 2, ACK_SEQ1_US = 4, BURST_BYTES = 128,
};

static uint32_t ticks_per_us;
static gpio_link_config_t pins;
static uint32_t bit_cycles[GPIO_LINK_CLOCK_STEPS];

static unsigned speed_index;
static unsigned clean_frames;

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

// A falling DATA edge after READY starts a short burst on the shared 240 MHz clock.
static void IRAM_ATTR send_burst(const uint8_t *frame, size_t total)
{
    const uint32_t mask = 1U << pins.data_out;
    REG_WRITE(GPIO_OUT_W1TC_REG, mask);
    uint32_t next = esp_cpu_get_cycle_count() + SYNC_CYCLES;
    for (size_t i = 0; i < total; ++i) {
        uint8_t value = frame[i];
        for (unsigned bit = 0; bit < 8; ++bit) {
            volatile uint32_t *out = (value & 1U) ? &GPIO.out_w1ts : &GPIO.out_w1tc;
            while ((int32_t)(esp_cpu_get_cycle_count() - next) < 0) {}
            *out = mask;
            value >>= 1;
            next += BIT_CYCLES;
        }
        next += BYTE_GAP_CYCLES;
        if (i == 0) next += HEADER_GAP_CYCLES;
    }
}

static uint8_t IRAM_ATTR decode_byte(const uint32_t *samples)
{
    uint32_t value = 0;
    for (unsigned bit = 0; bit < 8; ++bit) {
        value |= ((samples[bit] >> pins.data_in) & 1U) << bit;
    }
    return (uint8_t)value;
}

static size_t IRAM_ATTR receive_burst(uint8_t *frame, uint32_t sync)
{
    static uint32_t samples[FAST_FRAME_SIZE][8];
    // Compensate for the time spent detecting the falling edge on GPIO.
    uint32_t next = sync + SYNC_CYCLES - 12;
    size_t total = SHORT_HEADER_BYTES;
    for (size_t i = 0; i < total; ++i) {
        uint32_t *dest = samples[i];
        for (unsigned bit = 0; bit < 8; ++bit) {
            while ((int32_t)(esp_cpu_get_cycle_count() - next) < 0) {}
            *dest++ = REG_READ(GPIO_IN_REG);
            next += BIT_CYCLES;
        }
        next += BYTE_GAP_CYCLES;
        if (i == 0) {
            frame[0] = decode_byte(samples[0]);
            size_t length = frame[0] & SHORT_LEN_MAX;
            if (!length || length > FAST_MAX_PAYLOAD) return 0;
            total = SHORT_HEADER_BYTES + length + CRC_BYTES;
            next += HEADER_GAP_CYCLES;
        }
    }
    for (size_t i = SHORT_HEADER_BYTES; i < total; ++i) {
        frame[i] = decode_byte(samples[i]);
    }
    return total;
}

bool IRAM_ATTR gpio_phy_send(const uint8_t *frame, size_t total, bool fast)
{
    const uint32_t clk_mask = 1U << pins.clk_in, data_mask = 1U << pins.data_out;
    REG_WRITE(GPIO_OUT_W1TC_REG, data_mask);
    if (!wait_pin(pins.clk_in, false, 320)) {
        REG_WRITE(GPIO_OUT_W1TS_REG, data_mask);
        return false;
    }

    UBaseType_t irq = portSET_INTERRUPT_MASK_FROM_ISR();
    REG_WRITE(GPIO_OUT_W1TS_REG, data_mask);
    if (!wait_pin(pins.clk_in, true, 40)) goto timeout;
    if (fast) send_burst(frame, total);
    for (size_t i = 0; !fast && i < total; ++i) {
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
                if (esp_cpu_get_cycle_count() - start >= limit) goto timeout;
            }
            *output = data_mask;
            expected ^= clk_mask;
            value >>= 1;
        }
    }
    const unsigned width = ((frame[0] & 0x80) ? ACK_SEQ1_US : ACK_SEQ0_US) / (fast ? 2 : 1);
    bool ack_started = wait_pin(pins.clk_in, false, ACK_FAST_WAIT_US);
    uint32_t pulse_start = esp_cpu_get_cycle_count();
    REG_WRITE(GPIO_OUT_W1TS_REG, data_mask);
    if (!ack_started) {
        portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
        const uint32_t timeout_us = total <= BURST_BYTES ? SHORT_ACK_TIMEOUT_US : ACK_TIMEOUT_US;
        if (!wait_pin(pins.clk_in, false, timeout_us - ACK_FAST_WAIT_US)) return false;
        pulse_start = esp_cpu_get_cycle_count();
        irq = portSET_INTERRUPT_MASK_FROM_ISR();
    }
    bool ended = wait_pin(pins.clk_in, true, width + 1);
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

static size_t IRAM_ATTR receive_frame(uint8_t *frame, uint32_t sample_cycles, bool *fast)
{
    const uint32_t clock_mask = 1U << pins.clk_out;
    const unsigned input = pins.data_in;
    size_t total = SHORT_HEADER_BYTES;
    UBaseType_t irq = portSET_INTERRUPT_MASK_FROM_ISR();
    REG_WRITE(GPIO_OUT_W1TC_REG, 1U << pins.clk_out);
    bool started = wait_pin(pins.data_in, true, 320);
    REG_WRITE(GPIO_OUT_W1TS_REG, 1U << pins.clk_out);
    if (!started) {
        portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
        return 0;
    }
    // DDR leaves DATA high until the first CLK edge. A low DATA selects a burst.
    uint32_t start = esp_cpu_get_cycle_count();
    while ((uint32_t)(esp_cpu_get_cycle_count() - start) < ticks_per_us) {
        if (!(REG_READ(GPIO_IN_REG) & (1U << pins.data_in))) {
            uint32_t sync = esp_cpu_get_cycle_count();
            *fast = true;
            total = receive_burst(frame, sync);
            portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
            return total;
        }
    }
    for (size_t i = 0; i < total; ++i) {
        if (i && i % BURST_BYTES == 0) {
            portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
            esp_rom_delay_us(64);
            irq = portSET_INTERRUPT_MASK_FROM_ISR();
        }
        uint32_t value = 0, sample = 0;
        for (unsigned bit = 0; bit < 8; ++bit) {
            volatile uint32_t *clock = (bit & 1U) ? &GPIO.out_w1ts : &GPIO.out_w1tc;
            *clock = clock_mask;
            const uint32_t edge = esp_cpu_get_cycle_count();
            value = (value >> 1) | (((sample >> input) & 1U) << 7);
            while ((uint32_t)(esp_cpu_get_cycle_count() - edge) < sample_cycles) {}
            sample = REG_READ(GPIO_IN_REG);
        }
        value = (value >> 1) | (((sample >> input) & 1U) << 7);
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

static void data_isr(void *task)
{
    BaseType_t wake = pdFALSE;
    vTaskNotifyGiveFromISR(task, &wake);
    if (wake) portYIELD_FROM_ISR();
}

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

    ticks_per_us = esp_rom_get_cpu_ticks_per_us();
    for (unsigned i = 0; i < GPIO_LINK_CLOCK_STEPS; ++i) {
        uint32_t hz = config->clock_hz[i];
        if (!hz || hz > 2400000 || (i && hz > config->clock_hz[i - 1])) {
            return ESP_ERR_INVALID_ARG;
        }
        bit_cycles[i] = (ticks_per_us * 1000000 + hz) / (2 * hz);
    }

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

size_t IRAM_ATTR gpio_phy_receive(uint8_t *frame, bool *fast)
{
    *fast = false;
    for (;;) {
        if (wait_pin(pins.data_in, false, 1000)) break;
        gpio_intr_enable(pins.data_in);
        if (REG_READ(GPIO_IN_REG) & (1U << pins.data_in)) ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        gpio_intr_disable(pins.data_in);
        ulTaskNotifyTake(pdTRUE, 0);
        if (!(REG_READ(GPIO_IN_REG) & (1U << pins.data_in))) break;
    }
    return receive_frame(frame, bit_cycles[speed_index], fast);
}

void gpio_phy_reject(bool fast)
{
    clean_frames = 0;
    if (fast) {
        // A corrupt length may leave TX sending the rest of the burst.
        esp_rom_delay_us(BURST_LIMIT_CYCLES / 240 + 1);
    } else if (speed_index + 1 < GPIO_LINK_CLOCK_STEPS) {
        ++speed_index;
    }
    if (!wait_pin(pins.data_in, true, 320)) vTaskDelay(1);
}

void IRAM_ATTR gpio_phy_ack(unsigned seq, bool fast, bool duplicate)
{
    const unsigned width = (seq ? ACK_SEQ1_US : ACK_SEQ0_US) / (fast ? 2 : 1);
    const uint32_t ack_cycles = width * ticks_per_us;
    UBaseType_t irq = portSET_INTERRUPT_MASK_FROM_ISR();
    uint32_t ack_start = esp_cpu_get_cycle_count();
    REG_WRITE(GPIO_OUT_W1TC_REG, 1U << pins.clk_out);
    while (esp_cpu_get_cycle_count() - ack_start < ack_cycles) {}
    REG_WRITE(GPIO_OUT_W1TS_REG, 1U << pins.clk_out);
    portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);

    if (!duplicate && !fast && speed_index > 0 && ++clean_frames == CLEAN_FRAMES_TO_SPEED_UP) {
        --speed_index;
        clean_frames = 0;
    }
}
