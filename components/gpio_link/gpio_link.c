#include "gpio_link.h"
#include "gpio_phy.h"

#include <string.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"

static TaskHandle_t receiver;
static bool burst_supported;
static gpio_link_tx_stats_t last_tx;
static bool burst_calibrated;  // TX only.
static unsigned burst_cooldown, burst_failures;
static bool calibration_started;
static size_t rx_training_length;  // RX only, set by DDR control frames.
static unsigned rx_scan_ok, rx_scan_crc, rx_scan_sync, rx_scan_late, rx_scan_pattern;
enum { CONTROL_TRY_PHASE = 1, CONTROL_COMMIT_PHASE = 2, CONTROL_VERIFY_PHASE = 3,
       PHASE_COUNT = (BURST_PHASE_MAX - BURST_PHASE_MIN) / BURST_PHASE_STEP + 1,
       SCAN_TRIALS = 4, VERIFY_TRIALS = 24 };

static inline __attribute__((always_inline)) uint8_t training_byte(unsigned i, unsigned seq)
{
    static const uint8_t pattern[BURST_SCAN_BYTES] = {
        0x55, 0xAA, 0x00, 0xFF, 0xE4, 0x1B, 0x93, 0x6C,
        0xD2, 0x17, 0x83, 0xBA, 0x69, 0xC5, 0x3E, 0x81
    };
    uint8_t value = pattern[i % sizeof(pattern)] ^ (uint8_t)((i / sizeof(pattern)) * 0x39U);
    return seq ? (uint8_t)~value : value;
}

// Reserved extended-length zero: never a valid application frame.
// Phase is encoded on DATA with CRC8. ACK does not consume application SEQ.
static void send_control(unsigned command, int phase, unsigned period, unsigned gap)
{
    uint8_t frame[BURST_CONTROL_BYTES] = {0, 0, 0, command,
                                        (uint8_t)(phase - BURST_PHASE_MIN),
                                        (uint8_t)period, (uint8_t)gap, 0};
    frame[sizeof(frame) - 1] = esp_rom_crc8_le(0, frame, sizeof(frame) - 1);
    unsigned failures = 0;
    while (!gpio_phy_send(frame, sizeof(frame), false)) {
        if (++failures % 20 == 1) ESP_LOGW("gpio_link", "Waiting for calibration control ACK");
        vTaskDelay(pdMS_TO_TICKS(50) + 1);
    }
    // RX applied these values before sending ACK. TX now applies its own.
    gpio_phy_set_tx_timing(period, gap);
}

static bool probe_burst(unsigned seq, size_t length)
{
    uint8_t frame[LONG_HEADER_BYTES + FAST_MAX_PAYLOAD + CRC_BYTES];
    const size_t header = length <= SHORT_LEN_MAX ? SHORT_HEADER_BYTES : LONG_HEADER_BYTES;
    frame[0] = (uint8_t)((seq & 1U) << 7);
    if (header == LONG_HEADER_BYTES) {
        frame[1] = (uint8_t)length;
        frame[2] = (uint8_t)(length >> 8);
    }
    const size_t total = header + length + CRC_BYTES;
    for (size_t i = 0; i < length; ++i) frame[header+i] = training_byte(i, seq & 1U);
    frame[total-1] = esp_rom_crc8_le(0, frame, total-1);
    bool ok = gpio_phy_send(frame, total, true);
    // Give RX time to discard an incomplete or corrupt Burst before control/retry.
    if (!ok) esp_rom_delay_us(BURST_RETRY_GAP_US);
    return ok;
}

esp_err_t gpio_link_driver_install(const gpio_link_config_t *config)
{
    if (!config) return ESP_ERR_INVALID_ARG;
    if (receiver) return ESP_ERR_INVALID_STATE;
    esp_err_t err = gpio_phy_init(config);
    if (err != ESP_OK) return err;
    burst_supported = config->enable_burst && esp_rom_get_cpu_ticks_per_us() == 240;
    receiver = xTaskGetCurrentTaskHandle();
    ESP_LOGI("gpio_link", "GPIO READ 256 accesses cycles=%" PRIu32, gpio_phy_gpio_read_cycles());
    return ESP_OK;
}

gpio_link_tx_stats_t gpio_link_get_tx_stats(void)
{
    return last_tx;
}

// At each period/gap, find a passing phase window using short frames,
// then validate a full 508-byte frame. Keep the verification time for
// comparing profiles that are all error-free.
static bool calibrate_profile(unsigned period, unsigned gap, int *phase_out, int64_t *time_out)
{
    unsigned scores[PHASE_COUNT] = {0};
    unsigned best_start = 0, best_width = 0, width = 0;
    unsigned late = 0, ack_timeout = 0, ack_width = 0, other = 0;
    char chart[PHASE_COUNT + 1];
    for (unsigned i = 0; i < PHASE_COUNT; ++i) {
        int phase = BURST_PHASE_MIN + (int)i * BURST_PHASE_STEP;
        send_control(CONTROL_TRY_PHASE, phase, period, gap);
        for (unsigned seq = 0; seq < SCAN_TRIALS; ++seq) {
            if (probe_burst(seq, BURST_SCAN_BYTES)) ++scores[i];
            else if (gpio_phy_tx_late()) ++late;
            else if (gpio_phy_tx_ack_timeout()) ++ack_timeout;
            else if (gpio_phy_tx_ack_width()) ++ack_width;
            else ++other;
        }
        chart[i] = (char)('0' + scores[i]);
        if (scores[i] == SCAN_TRIALS) {
            if (++width > best_width) {
                best_width = width;
                best_start = i + 1 - width;
            }
        } else width = 0;
        if ((i + 1) % 8 == 0) vTaskDelay(1);
    }
    chart[PHASE_COUNT] = '\0';
    ESP_LOGI("gpio_link", "SCAN period=%u gap=%u phase_first=%d step=%d pass=%s tx_late=%u ack_timeout=%u ack_width=%u other=%u",
             period, gap, BURST_PHASE_MIN, BURST_PHASE_STEP, chart, late, ack_timeout, ack_width, other);
    if (!best_width) return false;
    unsigned center = best_start + (best_width - 1) / 2;
    for (unsigned distance = 0; distance < PHASE_COUNT; ++distance) {
        for (unsigned i = 0; i < PHASE_COUNT; ++i) {
            unsigned offset = i > center ? i - center : center - i;
            if (offset != distance || scores[i] != SCAN_TRIALS) continue;
            int phase = BURST_PHASE_MIN + (int)i * BURST_PHASE_STEP;
            send_control(CONTROL_VERIFY_PHASE, phase, period, gap);
            unsigned passed = 0;
            late = ack_timeout = ack_width = other = 0;
            const int64_t start = esp_timer_get_time();
            for (unsigned seq = 0; seq < VERIFY_TRIALS; ++seq) {
                if (probe_burst(seq, FAST_MAX_PAYLOAD)) ++passed;
                else if (gpio_phy_tx_late()) ++late;
                else if (gpio_phy_tx_ack_timeout()) ++ack_timeout;
                else if (gpio_phy_tx_ack_width()) ++ack_width;
                else ++other;
            }
            int64_t elapsed = esp_timer_get_time() - start;
            ESP_LOGI("gpio_link", "VERIFY period=%u gap=%u phase=%d bytes=%u pass=%u/%u elapsed_us=%" PRId64 " tx_late=%u ack_timeout=%u ack_width=%u other=%u",
                     period, gap, phase, FAST_MAX_PAYLOAD, passed, VERIFY_TRIALS,
                     elapsed, late, ack_timeout, ack_width, other);
            if (passed == VERIFY_TRIALS) {
                *phase_out = phase;
                *time_out = elapsed;
                return true;
            }
        }
    }
    return false;
}

bool gpio_link_calibrate_burst(void)
{
    if (!burst_supported) return false;
    if (!calibration_started)
        ESP_LOGI("gpio_link", "GPIO WRITE 256 accesses cycles=%" PRIu32, gpio_phy_gpio_write_cycles());
    calibration_started = true;
    const int64_t start = esp_timer_get_time();
    // Prefer the final setting verified on the board. Check it again using
    // 24 full-length frames so a different cable can trigger recalibration.
    enum { PREFERRED_PERIOD = 42, PREFERRED_GAP = 16, PREFERRED_PHASE = -14 };
    unsigned selected_period = PREFERRED_PERIOD, selected_gap = PREFERRED_GAP;
    int selected_phase = PREFERRED_PHASE;
    send_control(CONTROL_VERIFY_PHASE, selected_phase, selected_period, selected_gap);
    unsigned passed = 0;
    const int64_t verify_start = esp_timer_get_time();
    for (; passed < VERIFY_TRIALS; ++passed) {
        if (!probe_burst(passed, FAST_MAX_PAYLOAD)) break;
    }
    burst_calibrated = passed == VERIFY_TRIALS;
    ESP_LOGI("gpio_link", "PREFERRED period=%u gap=%u phase=%d pass=%u/%u elapsed_us=%" PRId64,
             selected_period, selected_gap, selected_phase, passed, VERIFY_TRIALS,
             esp_timer_get_time() - verify_start);

    // On failure, first redetect the phase at the preferred speed, then
    // try the slower configurations known to work. Stop at the first
    // verified configuration, with DDR as the final fallback.
    if (!burst_calibrated) {
        static const struct { uint8_t period, gap; } profiles[] = {
            {42,16}, {44,16}, {48,16}, {52,16}, {52,48}
        };
        for (unsigned i = 0; i < sizeof(profiles)/sizeof(profiles[0]); ++i) {
            int phase;
            int64_t elapsed;
            unsigned period = profiles[i].period, gap = profiles[i].gap;
            bool ok = calibrate_profile(period, gap, &phase, &elapsed);
            if (ok) {
                selected_period = period;
                selected_gap = gap;
                selected_phase = phase;
                burst_calibrated = true;
                break;
            }
            ESP_LOGW("gpio_link", "PROFILE FAIL period=%u gap=%u", period, gap);
            send_control(CONTROL_COMMIT_PHASE, -12, period, gap);
            vTaskDelay(pdMS_TO_TICKS(60) + 1);
        }
    }
    if (!burst_calibrated) {
        selected_period = BURST_PERIOD_MAX;
        selected_gap = BURST_GAP_MAX;
        selected_phase = -12;
    }
    send_control(CONTROL_COMMIT_PHASE, selected_phase, selected_period, selected_gap);
    burst_failures = 0;
    burst_cooldown = burst_calibrated ? 0 : 64;
    ESP_LOGI("gpio_link", "CAL DONE mode=%s period=%u gap=%u phase=%d max_payload=%u elapsed_us=%" PRId64,
             burst_calibrated ? "BURST" : "DDR", selected_period, selected_gap, selected_phase,
             FAST_MAX_PAYLOAD, esp_timer_get_time() - start);
    vTaskDelay(pdMS_TO_TICKS(300) + 1);
    return burst_calibrated;
}

int IRAM_ATTR gpio_link_write(const void *data, size_t length)
{
    static uint8_t tx_seq;
    static uint8_t frame[FRAME_SIZE];
    if (!length) return 0;
    if (!receiver || !data || length > GPIO_LINK_MAX_PAYLOAD) return -1;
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
    if (calibration_started && !burst_cooldown && !burst_calibrated &&
        length <= FAST_MAX_PAYLOAD) gpio_link_calibrate_burst();
    const bool fast = burst_calibrated && length <= FAST_MAX_PAYLOAD && !burst_cooldown;
    while (!gpio_phy_send(frame, end + CRC_BYTES, fast && retries == 0)) {
        ++retries;
        if (retries == 1) {
            esp_rom_delay_us(fast ? BURST_RETRY_GAP_US : 32);
        } else {
            if (retries == 4) ESP_LOGW("gpio_link", "Waiting for link");
            vTaskDelay(retries < 4 ? 1 : pdMS_TO_TICKS(50));
        }
    }
    int64_t elapsed = esp_timer_get_time() - start;
    if (fast && retries) {
        burst_cooldown = CLEAN_FRAMES_TO_SPEED_UP;
        if (++burst_failures >= 3) burst_calibrated = false;
    } else if (fast) {
        burst_failures = 0;
    } else if (burst_cooldown) {
        if (retries && burst_calibrated) burst_cooldown = CLEAN_FRAMES_TO_SPEED_UP;
        else --burst_cooldown;
    }
    tx_seq ^= 1;
    last_tx = (gpio_link_tx_stats_t){.elapsed_us = elapsed, .retries = retries, .used_burst = fast && !retries};
    return (int)length;
}

// Verify training bytes in an optimized loop before sending the ACK.
static bool __attribute__((optimize("O2"), noinline)) verify_training(
    const uint8_t *data, size_t length, unsigned seq)
{
    for (size_t i = 0; i < length; ++i) {
        if (data[i] != training_byte(i, seq)) return false;
    }
    return true;
}

int IRAM_ATTR gpio_link_read(void *data, size_t capacity)
{
    static uint8_t frame[FRAME_SIZE];
    static int last_seq = -1;
    static size_t offset, remaining;
    if (!capacity) return 0;
    if (!data || receiver != xTaskGetCurrentTaskHandle()) return -1;

    while (!remaining) {
        bool fast;
        size_t total = gpio_phy_receive(frame, &fast);
        if (!total || esp_rom_crc8_le(0, frame, total - CRC_BYTES) != frame[total - CRC_BYTES]) {
            if (rx_training_length && fast) {
                if (gpio_phy_rx_late()) ++rx_scan_late;
                else if (!total) ++rx_scan_sync;
                else ++rx_scan_crc;
            }
            gpio_phy_reject(fast);
            continue;
        }

        // Control and training packets have reserved length encodings.
        // They never modify last_seq, remaining, or the application buffer.
        if (!fast && total == BURST_CONTROL_BYTES && !(frame[0] & SHORT_LEN_MAX) &&
            !frame[1] && !frame[2]) {
            int phase = BURST_PHASE_MIN + frame[4];
            unsigned period = frame[5], gap = frame[6];
            if (phase > BURST_PHASE_MAX || period < BURST_PERIOD_MIN ||
                period > BURST_PERIOD_MAX || gap > BURST_GAP_MAX ||
                (frame[3] != CONTROL_TRY_PHASE && frame[3] != CONTROL_VERIFY_PHASE &&
                 frame[3] != CONTROL_COMMIT_PHASE)) {
                gpio_phy_reject(false);
                continue;
            }
            rx_training_length = frame[3] == CONTROL_TRY_PHASE ? BURST_SCAN_BYTES :
                                 frame[3] == CONTROL_VERIFY_PHASE ? FAST_MAX_PAYLOAD : 0;
            gpio_phy_set_rx_timing(phase, rx_training_length, period, gap);
            gpio_phy_ack(frame[0] >> 7, false, true);
            if (!rx_training_length) {
                if (rx_scan_ok || rx_scan_crc || rx_scan_sync || rx_scan_late || rx_scan_pattern)
                    ESP_LOGI("gpio_link", "SCAN RX period=%u gap=%u ok=%u crc=%u sync=%u late=%u pattern=%u",
                             period, gap, rx_scan_ok, rx_scan_crc, rx_scan_sync, rx_scan_late, rx_scan_pattern);
                rx_scan_ok = rx_scan_crc = rx_scan_sync = rx_scan_late = rx_scan_pattern = 0;
            }
            continue;
        }
        if (rx_training_length) {
            const size_t header = rx_training_length <= SHORT_LEN_MAX ?
                                  SHORT_HEADER_BYTES : LONG_HEADER_BYTES;
            bool valid = fast && !(frame[0] & SHORT_LEN_MAX) &&
                         total == header + rx_training_length + CRC_BYTES;
            if (valid && header == LONG_HEADER_BYTES)
                valid = (frame[1] | ((size_t)frame[2] << 8)) == rx_training_length;
            if (valid) valid = verify_training(frame + header, rx_training_length, frame[0] >> 7);
            if (valid) {
                ++rx_scan_ok;
                gpio_phy_ack(frame[0] >> 7, true, true);
            } else {
                ++rx_scan_pattern;
                gpio_phy_reject(fast);
            }
            continue;
        }

        int seq = frame[0] >> 7;
        bool duplicate = seq == last_seq;
        gpio_phy_ack(seq, fast, duplicate);
        if (duplicate) continue;

        last_seq = seq;
        offset = (frame[0] & SHORT_LEN_MAX) ? SHORT_HEADER_BYTES : LONG_HEADER_BYTES;
        remaining = total - offset - CRC_BYTES;
    }
    size_t count = remaining < capacity ? remaining : capacity;
    memcpy(data, frame + offset, count);
    offset += count;
    remaining -= count;
    return (int)count;
}
