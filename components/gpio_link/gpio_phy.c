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
    ACK_FAST_WAIT_US = 8, SHORT_ACK_TIMEOUT_US = 64, ACK_TIMEOUT_US = 6000,
    ACK_SEQ0_US = 2, ACK_SEQ1_US = 4, IRQ_INTERVAL_BYTES = 128,
};

static uint32_t ticks_per_us;
enum { DATA_OUT = GPIO_NUM_4, DATA_IN = GPIO_NUM_19,
       CLK_OUT = GPIO_NUM_18, CLK_IN = GPIO_NUM_5 };
static const uint32_t clock_hz[] = {3000000, 2000000, 1000000};
static unsigned rate, successes;

// RX alone controls the clock. CRC failures slow it down.
static void adjust_rate(bool valid)
{
    if (!valid) {
        successes = 0;
        if (rate < 2) ++rate;
    } else if (++successes >= 10) {
        successes = 0;
        if (rate > 0) --rate;
    }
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

bool IRAM_ATTR gpio_phy_send(const uint8_t *frame, size_t total)
{
    const uint32_t clk_mask = 1U << CLK_IN, data_mask = 1U << DATA_OUT;
    REG_WRITE(GPIO_OUT_W1TC_REG, data_mask);
    if (!wait_pin(CLK_IN, false, 320)) {
        REG_WRITE(GPIO_OUT_W1TS_REG, data_mask);
        return false;
    }

    UBaseType_t irq = portSET_INTERRUPT_MASK_FROM_ISR();
    REG_WRITE(GPIO_OUT_W1TS_REG, data_mask);
    if (!wait_pin(CLK_IN, true, 40)) goto timeout;
    for (size_t i = 0; i < total; ++i) {
        if (i && i % IRQ_INTERVAL_BYTES == 0) {
            portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
            irq = portSET_INTERRUPT_MASK_FROM_ISR();
        }
        uint8_t value = frame[i];
        const uint32_t limit = (i % IRQ_INTERVAL_BYTES == 0 ? 256 : 64) * ticks_per_us;
        const uint32_t start = esp_cpu_get_cycle_count();
        uint32_t expected = 0;
        for (unsigned bit = 0; bit < 8; ++bit) {
            // Select DATA register before waiting for the next clock edge.
            volatile uint32_t *output = (value & 1U) ? &GPIO.out_w1ts : &GPIO.out_w1tc;
            while ((REG_READ(GPIO_IN_REG) & clk_mask) != expected) {
                if (esp_cpu_get_cycle_count() - start >= limit) goto timeout;
            }
            *output = data_mask;
            expected ^= clk_mask;
            value >>= 1;
        }
    }
    const unsigned width = (frame[0] & 0x80) ? ACK_SEQ1_US : ACK_SEQ0_US;
    bool ack_started = wait_pin(CLK_IN, false, ACK_FAST_WAIT_US);
    uint32_t pulse_start = esp_cpu_get_cycle_count();
    REG_WRITE(GPIO_OUT_W1TS_REG, data_mask);
    if (!ack_started) {
        portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
        const uint32_t timeout_us = total <= IRQ_INTERVAL_BYTES ? SHORT_ACK_TIMEOUT_US : ACK_TIMEOUT_US;
        if (!wait_pin(CLK_IN, false, timeout_us - ACK_FAST_WAIT_US)) return false;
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

static size_t IRAM_ATTR receive_frame(uint8_t *frame, uint32_t delay_cycles)
{
    const uint32_t clock_mask = 1U << CLK_OUT;
    const unsigned input = DATA_IN;
    size_t total = HEADER_BYTES;
    UBaseType_t irq = portSET_INTERRUPT_MASK_FROM_ISR();
    REG_WRITE(GPIO_OUT_W1TC_REG, 1U << CLK_OUT);
    bool started = wait_pin(DATA_IN, true, 320);
    REG_WRITE(GPIO_OUT_W1TS_REG, 1U << CLK_OUT);
    if (!started) {
        portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
        return 0;
    }
    // Allow TX to see READY released before the first falling clock edge.
    esp_rom_delay_us(1);
    // Finish each byte before the next edge so TX has time to load its next byte.
    for (size_t i = 0; i < total; ++i) {
        if (i && i % IRQ_INTERVAL_BYTES == 0) {
            portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
            esp_rom_delay_us(64);
            irq = portSET_INTERRUPT_MASK_FROM_ISR();
        }
        uint32_t value = 0;
        for (unsigned bit = 0; bit < 8; ++bit) {
            volatile uint32_t *clock = (bit & 1U) ? &GPIO.out_w1ts : &GPIO.out_w1tc;
            *clock = clock_mask;
            const uint32_t edge = esp_cpu_get_cycle_count();
            while ((uint32_t)(esp_cpu_get_cycle_count() - edge) < delay_cycles) {}
            uint32_t sample = REG_READ(GPIO_IN_REG);
            value |= ((sample >> input) & 1U) << bit;
        }
        frame[i] = value;
        if (i == HEADER_BYTES - 1) {
            size_t length = frame[1] | ((size_t)frame[2] << 8);
            if ((frame[0] & 0x7f) || !length || length > GPIO_LINK_MAX_PAYLOAD) {
                total = 0;
                break;
            }
            total = HEADER_BYTES + length + CRC_BYTES;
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

esp_err_t gpio_phy_init(void)
{
    ticks_per_us = esp_rom_get_cpu_ticks_per_us();
    gpio_config_t io = {
        .pin_bit_mask = (1ULL << DATA_IN) | (1ULL << CLK_IN),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    esp_err_t err = gpio_config(&io);
    if (err != ESP_OK) return err;
    REG_WRITE(GPIO_OUT_W1TS_REG, (1U << DATA_OUT) | (1U << CLK_OUT));
    io.pin_bit_mask = (1ULL << DATA_OUT) | (1ULL << CLK_OUT);
    io.mode = GPIO_MODE_OUTPUT;
    io.pull_up_en = GPIO_PULLUP_DISABLE;
    err = gpio_config(&io);
    if (err != ESP_OK) return err;

    err = gpio_install_isr_service(0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    err = gpio_set_intr_type(DATA_IN, GPIO_INTR_NEGEDGE);
    if (err != ESP_OK) return err;
    err = gpio_isr_handler_add(DATA_IN, data_isr, xTaskGetCurrentTaskHandle());
    if (err != ESP_OK) return err;
    return gpio_intr_disable(DATA_IN);
}

size_t IRAM_ATTR gpio_phy_receive(uint8_t *frame)
{
    for (;;) {
        if (wait_pin(DATA_IN, false, 1000)) break;
        gpio_intr_enable(DATA_IN);
        if (REG_READ(GPIO_IN_REG) & (1U << DATA_IN)) ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        gpio_intr_disable(DATA_IN);
        ulTaskNotifyTake(pdTRUE, 0);
        if (!(REG_READ(GPIO_IN_REG) & (1U << DATA_IN))) break;
    }
    uint32_t hz = clock_hz[rate];
    return receive_frame(frame, (ticks_per_us * 1000000 + hz) / (2 * hz));
}

void gpio_phy_reject(void)
{
    adjust_rate(false);
    if (!wait_pin(DATA_IN, true, 320)) vTaskDelay(1);
}

void IRAM_ATTR gpio_phy_ack(unsigned seq, bool new_frame)
{
    const unsigned width = seq ? ACK_SEQ1_US : ACK_SEQ0_US;
    const uint32_t ack_cycles = width * ticks_per_us;
    UBaseType_t irq = portSET_INTERRUPT_MASK_FROM_ISR();
    uint32_t ack_start = esp_cpu_get_cycle_count();
    REG_WRITE(GPIO_OUT_W1TC_REG, 1U << CLK_OUT);
    while (esp_cpu_get_cycle_count() - ack_start < ack_cycles) {}
    REG_WRITE(GPIO_OUT_W1TS_REG, 1U << CLK_OUT);
    portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
    if (new_frame) adjust_rate(true);
}
