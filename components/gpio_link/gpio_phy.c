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
    FAST_FRAME_SIZE = LONG_HEADER_BYTES + FAST_MAX_PAYLOAD + CRC_BYTES,
    FAST_BLOCK_BYTES = 128,
    SYNC_CYCLES = 480, HEADER_GAP_CYCLES = 160,
    LONG_HEADER_GAP_CYCLES = 320,
    BLOCK_READY_TIMEOUT_US = 320, BLOCK_READY_MIN_US = 4, BLOCK_PREAMBLE_US = 2,
    BURST_LIMIT_CYCLES = SYNC_CYCLES + HEADER_GAP_CYCLES + LONG_HEADER_GAP_CYCLES +
        FAST_FRAME_SIZE * (8 * BURST_PERIOD_MAX + BURST_GAP_MAX),
    ACK_FAST_WAIT_US = 8, SHORT_ACK_TIMEOUT_US = 64, ACK_TIMEOUT_US = 6000,
    LONG_BURST_ACK_WAIT_US = 300, LONG_BURST_ACK_TIMEOUT_US = 500,
    ACK_SEQ0_US = 2, ACK_SEQ1_US = 4, BURST_BYTES = 128,
};

static uint32_t ticks_per_us;
static gpio_link_config_t pins;
static uint32_t bit_cycles[GPIO_LINK_CLOCK_STEPS];

static unsigned speed_index;
static unsigned clean_frames;
static int rx_burst_phase = -12;   // RX only, set by a DDR control frame.
static size_t rx_burst_training_length;
// Each task owns its timing. Only CRC-protected control frames on DATA
// coordinate the two settings.
static unsigned tx_burst_period = BURST_PERIOD_MAX, tx_burst_gap = BURST_GAP_MAX;
static unsigned rx_burst_period = BURST_PERIOD_MAX, rx_burst_gap = BURST_GAP_MAX;
static bool tx_ack_timeout, tx_ack_width; // TX only.
static bool tx_late, rx_late;     // Each flag is accessed only by its own task.

void gpio_phy_set_tx_timing(unsigned period, unsigned gap)
{
    tx_burst_period = period;
    tx_burst_gap = gap;
}

void gpio_phy_set_rx_timing(int phase, size_t training_length, unsigned period, unsigned gap)
{
    rx_burst_phase = phase;
    rx_burst_training_length = training_length <= FAST_MAX_PAYLOAD ? training_length : 0;
    rx_burst_period = period;
    rx_burst_gap = gap;
}
bool gpio_phy_tx_late(void) { return tx_late; }
bool gpio_phy_tx_ack_timeout(void) { return tx_ack_timeout; }
bool gpio_phy_tx_ack_width(void) { return tx_ack_width; }
bool gpio_phy_rx_late(void) { return rx_late; }

// Local measurements before traffic: no GPIO level changes during the write test.
uint32_t IRAM_ATTR __attribute__((optimize("O2"))) gpio_phy_gpio_read_cycles(void)
{
    UBaseType_t irq = portSET_INTERRUPT_MASK_FROM_ISR();
    uint32_t start = esp_cpu_get_cycle_count();
    for (unsigned i = 0; i < 256; ++i) (void)REG_READ(GPIO_IN_REG);
    uint32_t elapsed = esp_cpu_get_cycle_count() - start;
    portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
    return elapsed;
}

uint32_t IRAM_ATTR __attribute__((optimize("O2"))) gpio_phy_gpio_write_cycles(void)
{
    UBaseType_t irq = portSET_INTERRUPT_MASK_FROM_ISR();
    const uint32_t mask = 1U << pins.data_out;
    uint32_t start = esp_cpu_get_cycle_count();
    for (unsigned i = 0; i < 256; ++i) REG_WRITE(GPIO_OUT_W1TS_REG, mask);
    (void)REG_READ(GPIO_OUT_REG);
    uint32_t elapsed = esp_cpu_get_cycle_count() - start;
    portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
    return elapsed;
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

// After decoding a block, RX holds CLK low until TX replies with DATA low.
// A READY lasting at least 4 us cannot be confused with the 1/2-us final ACK.
static bool IRAM_ATTR tx_block_ready(uint32_t mask, UBaseType_t *irq)
{
    REG_WRITE(GPIO_OUT_W1TS_REG, mask);
    portCLEAR_INTERRUPT_MASK_FROM_ISR(*irq);
    bool ready = wait_pin(pins.clk_in, false, BLOCK_READY_TIMEOUT_US);
    *irq = portSET_INTERRUPT_MASK_FROM_ISR();
    if (!ready) return false;
    esp_rom_delay_us(BLOCK_READY_MIN_US);
    if (REG_READ(GPIO_IN_REG) & (1U << pins.clk_in)) return false;
    REG_WRITE(GPIO_OUT_W1TC_REG, mask);
    if (!wait_pin(pins.clk_in, true, BLOCK_READY_TIMEOUT_US)) return false;
    REG_WRITE(GPIO_OUT_W1TS_REG, mask);
    esp_rom_delay_us(BLOCK_PREAMBLE_US);
    return true;
}

// Each block starts with a falling DATA edge. Timing inside a block
// is the same as the original Burst; interrupts run at block boundaries.
static bool IRAM_ATTR __attribute__((optimize("O2"), noinline)) send_burst(
    const uint8_t *frame, size_t total, UBaseType_t *irq)
{
    const uint32_t mask = 1U << pins.data_out;
    const unsigned period = tx_burst_period, gap = tx_burst_gap;
    uint32_t next = esp_cpu_get_cycle_count() + SYNC_CYCLES;
    REG_WRITE(GPIO_OUT_W1TC_REG, mask);
    for (size_t i = 0; i < total; ++i) {
        uint8_t value = frame[i];
        #pragma GCC unroll 8
        for (unsigned bit = 0; bit < 8; ++bit) {
            volatile uint32_t *out = (value & 1U) ? &GPIO.out_w1ts : &GPIO.out_w1tc;
            while ((int32_t)(esp_cpu_get_cycle_count() - next) < 0) {}
            *out = mask;
            value >>= 1;
            next += period;
        }
        if ((int32_t)(esp_cpu_get_cycle_count() - next) >= 0) {
            tx_late = true;
            return false;
        }
        next += gap;
        if (i == 0) next += HEADER_GAP_CYCLES;
        // A zero length field is used for extended headers and training.
        // Both peers reserve time to decode bytes 1 and 2 in either case.
        if (i == 2 && !(frame[0] & SHORT_LEN_MAX)) next += LONG_HEADER_GAP_CYCLES;
        if ((i + 1) % FAST_BLOCK_BYTES == 0 && i + 1 < total) {
            // Preserve the final bit for its full interval before READY.
            while ((int32_t)(esp_cpu_get_cycle_count() - next) < 0) {}
            if (!tx_block_ready(mask, irq)) return false;
            next = esp_cpu_get_cycle_count() + SYNC_CYCLES;
            REG_WRITE(GPIO_OUT_W1TC_REG, mask);
        }
    }
    return true;
}

// Cache DATA's pin number and unroll the eight extracts. Decode whole blocks
// outside the timing-critical input loop, with no function call per byte.
static inline __attribute__((always_inline)) uint8_t decode_byte(
    const uint32_t *samples, unsigned input)
{
    uint32_t value = 0;
    #pragma GCC unroll 8
    for (unsigned bit = 0; bit < 8; ++bit)
        value |= ((samples[bit] >> input) & 1U) << bit;
    return (uint8_t)value;
}

static void IRAM_ATTR __attribute__((optimize("O2"), noinline)) decode_block(
    uint8_t *frame, const uint32_t samples[][8], size_t count, unsigned input)
{
    // Only the DATA bit is relevant. Test a cached mask when decoding a
    // completed block; keep the scheduled GPIO sampling loop unchanged.
    const uint32_t mask = 1U << input;
    for (size_t j = 0; j < count; ++j) {
        uint32_t value = 0;
        #pragma GCC unroll 8
        for (unsigned bit = 0; bit < 8; ++bit) {
            value |= (samples[j][bit] & mask) ? (1U << bit) : 0U;
        }
        frame[j] = (uint8_t)value;
    }
}

static bool IRAM_ATTR __attribute__((optimize("O2"), noinline)) detect_burst(uint32_t *sync, uint32_t timeout_cycles)
{
    const uint32_t mask = 1U << pins.data_in;
    const uint32_t start = esp_cpu_get_cycle_count();
    while ((uint32_t)(esp_cpu_get_cycle_count() - start) < timeout_cycles) {
        if (!(REG_READ(GPIO_IN_REG) & mask)) {
            *sync = esp_cpu_get_cycle_count();
            return true;
        }
    }
    return false;
}

static bool IRAM_ATTR rx_block_ready(uint32_t *sync, UBaseType_t *irq)
{
    const uint32_t mask = 1U << pins.clk_out;
    // TX leaves DATA high after the preceding block. RX acknowledges
    // readiness only after finishing its local decode.
    // Caller has already enabled interrupts to decode the previous block.
    bool idle = wait_pin(pins.data_in, true, BLOCK_READY_TIMEOUT_US);
    *irq = portSET_INTERRUPT_MASK_FROM_ISR();
    if (!idle) return false;
    REG_WRITE(GPIO_OUT_W1TC_REG, mask);
    bool started = wait_pin(pins.data_in, false, BLOCK_READY_TIMEOUT_US);
    REG_WRITE(GPIO_OUT_W1TS_REG, mask);
    if (!started || !wait_pin(pins.data_in, true, BLOCK_READY_TIMEOUT_US)) return false;
    return detect_burst(sync, BLOCK_READY_TIMEOUT_US * ticks_per_us);
}

static size_t IRAM_ATTR __attribute__((optimize("O2"), noinline)) receive_burst(
    uint8_t *frame, uint32_t sync, UBaseType_t *irq)
{
    // Reuse 4 KB for each block instead of retaining a whole frame of samples.
    static uint32_t samples[FAST_BLOCK_BYTES][8];
    const unsigned period = rx_burst_period, gap = rx_burst_gap;
    const unsigned input = pins.data_in;
    uint32_t next = sync + SYNC_CYCLES + rx_burst_phase;
    size_t total = SHORT_HEADER_BYTES;
    bool extended = false;
    size_t block_start = 0;
    for (size_t i = 0; i < total; ++i) {
        uint32_t *dest = samples[i - block_start];
        #pragma GCC unroll 8
        for (unsigned bit = 0; bit < 8; ++bit) {
            while ((int32_t)(esp_cpu_get_cycle_count() - next) < 0) {}
            *dest++ = REG_READ(GPIO_IN_REG);
            next += period;
        }
        if ((int32_t)(esp_cpu_get_cycle_count() - next) >= 0) {
            rx_late = true;
            return 0;
        }
        next += gap;
        if (i == 0) {
            frame[0] = decode_byte(samples[0], input);
            size_t length = frame[0] & SHORT_LEN_MAX;
            // Short training uses the known length from DDR control.
            // Long training and application frames both use the extended header.
            if (!length && rx_burst_training_length <= SHORT_LEN_MAX)
                length = rx_burst_training_length;
            if (!length) {
                extended = true;
                total = LONG_HEADER_BYTES;
            } else {
                if (length > FAST_MAX_PAYLOAD) return 0;
                total = SHORT_HEADER_BYTES + length + CRC_BYTES;
            }
            next += HEADER_GAP_CYCLES;
        }
        if (i == 2 && !(frame[0] & SHORT_LEN_MAX)) {
            next += LONG_HEADER_GAP_CYCLES;
            if (extended) {
                frame[1] = decode_byte(samples[1], input);
                frame[2] = decode_byte(samples[2], input);
                size_t length = frame[1] | ((size_t)frame[2] << 8);
                if (length <= SHORT_LEN_MAX || length > FAST_MAX_PAYLOAD) return 0;
                total = LONG_HEADER_BYTES + length + CRC_BYTES;
            }
        }
        if ((i + 1) % FAST_BLOCK_BYTES == 0 || i + 1 == total) {
            // The sender waits for READY between blocks, so the decoder can
            // finish here and the FreeRTOS tick can run during the pause.
            if (i + 1 < total) portCLEAR_INTERRUPT_MASK_FROM_ISR(*irq);
            decode_block(frame + block_start, samples, i + 1 - block_start, input);
            if (i + 1 < total) {
                if (!rx_block_ready(&sync, irq)) return 0;
                block_start = i + 1;
                next = sync + SYNC_CYCLES + rx_burst_phase;
            }
        }
    }
    return total;
}

// DDR transmit loop from C3b, preserving its bit order and timeout checks.
static bool IRAM_ATTR __attribute__((optimize("O2"), noinline)) send_ddr(
    const uint8_t *frame, size_t total, uint32_t clk_mask, uint32_t data_mask,
    UBaseType_t *irq)
{
    for (size_t i = 0; i < total; ++i) {
        if (i && i % BURST_BYTES == 0) {
            portCLEAR_INTERRUPT_MASK_FROM_ISR(*irq);
            *irq = portSET_INTERRUPT_MASK_FROM_ISR();
        }
        uint8_t value = frame[i];
        const uint32_t limit = (i % BURST_BYTES == 0 ? 256 : 64) * ticks_per_us;
        const uint32_t start = esp_cpu_get_cycle_count();
        uint32_t expected = 0;
        #pragma GCC unroll 8
        for (unsigned bit = 0; bit < 8; ++bit) {
            volatile uint32_t *output = (value & 1U) ? &GPIO.out_w1ts : &GPIO.out_w1tc;
            while ((REG_READ(GPIO_IN_REG) & clk_mask) != expected) {
                if (esp_cpu_get_cycle_count() - start >= limit) return false;
            }
            *output = data_mask;
            expected ^= clk_mask;
            value >>= 1;
        }
    }
    return true;
}

bool IRAM_ATTR gpio_phy_send(const uint8_t *frame, size_t total, bool fast)
{
    tx_late = tx_ack_timeout = tx_ack_width = false;
    const uint32_t clk_mask = 1U << pins.clk_in, data_mask = 1U << pins.data_out;
    REG_WRITE(GPIO_OUT_W1TC_REG, data_mask);
    if (!wait_pin(pins.clk_in, false, 320)) {
        REG_WRITE(GPIO_OUT_W1TS_REG, data_mask);
        return false;
    }

    UBaseType_t irq = portSET_INTERRUPT_MASK_FROM_ISR();
    REG_WRITE(GPIO_OUT_W1TS_REG, data_mask);
    if (!wait_pin(pins.clk_in, true, 40)) goto timeout;
    if (fast) {
        if (!send_burst(frame, total, &irq)) goto timeout;
    } else if (!send_ddr(frame, total, clk_mask, data_mask, &irq)) goto timeout;
    const unsigned width = ((frame[0] & 0x80) ? ACK_SEQ1_US : ACK_SEQ0_US) / (fast ? 2 : 1);
    // A longer Burst needs time to decode the stored GPIO samples and
    // check CRC. Keep polling during this bounded window to see a short ACK.
    const bool long_burst = fast && total > SHORT_HEADER_BYTES + BURST_SCAN_BYTES + CRC_BYTES;
    const uint32_t ack_wait_us = long_burst ? LONG_BURST_ACK_WAIT_US : ACK_FAST_WAIT_US;
    bool ack_started = wait_pin(pins.clk_in, false, ack_wait_us);
    uint32_t pulse_start = esp_cpu_get_cycle_count();
    REG_WRITE(GPIO_OUT_W1TS_REG, data_mask);
    if (!ack_started) {
        portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
        const uint32_t timeout_us = long_burst ? LONG_BURST_ACK_TIMEOUT_US :
            (total <= BURST_BYTES ? SHORT_ACK_TIMEOUT_US : ACK_TIMEOUT_US);
        if (!wait_pin(pins.clk_in, false, timeout_us - ack_wait_us)) {
            tx_ack_timeout = true;
            return false;
        }
        pulse_start = esp_cpu_get_cycle_count();
        irq = portSET_INTERRUPT_MASK_FROM_ISR();
    }
    bool ended = wait_pin(pins.clk_in, true, width + 1);
    uint32_t pulse = esp_cpu_get_cycle_count() - pulse_start;
    portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
    const uint32_t target = width * ticks_per_us;
    const uint32_t tolerance = ticks_per_us / 2;
    bool valid = ended && pulse >= target - tolerance && pulse <= target + tolerance;
    tx_ack_width = !valid;
    return valid;

timeout:
    REG_WRITE(GPIO_OUT_W1TS_REG, data_mask);
    portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
    return false;
}

// C2: optimize the DDR receive loop as well, keeping the original
// per-bit setup wait, byte decoding and 64-us pause between blocks.
static size_t IRAM_ATTR __attribute__((optimize("O2"), noinline)) receive_ddr(
    uint8_t *frame, uint32_t sample_cycles, uint32_t clock_mask, unsigned input,
    UBaseType_t *irq)
{
    size_t total = SHORT_HEADER_BYTES;
    for (size_t i = 0; i < total; ++i) {
        if (i && i % BURST_BYTES == 0) {
            portCLEAR_INTERRUPT_MASK_FROM_ISR(*irq);
            esp_rom_delay_us(64);
            *irq = portSET_INTERRUPT_MASK_FROM_ISR();
        }
        uint32_t value = 0, sample = 0;
        #pragma GCC unroll 8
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
            if (!length) {
                total = BURST_CONTROL_BYTES;
                continue;
            }
            if (length <= SHORT_LEN_MAX || length > GPIO_LINK_MAX_PAYLOAD) {
                total = 0;
                break;
            }
            total = LONG_HEADER_BYTES + length + CRC_BYTES;
        }
    }
    return total;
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
    uint32_t sync;
    if (detect_burst(&sync, ticks_per_us)) {
        *fast = true;
        total = receive_burst(frame, sync, &irq);
        portCLEAR_INTERRUPT_MASK_FROM_ISR(irq);
        return total;
    }
    total = receive_ddr(frame, sample_cycles, clock_mask, input, &irq);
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
    rx_late = false;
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
        // A corrupt length may leave TX sending or waiting for block READY.
        REG_WRITE(GPIO_OUT_W1TS_REG, 1U << pins.clk_out);
        esp_rom_delay_us(BURST_LIMIT_CYCLES / 240 + BLOCK_READY_TIMEOUT_US + 1);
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
