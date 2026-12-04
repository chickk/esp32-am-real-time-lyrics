#include "Touch.hpp"

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_log.h"

namespace {

constexpr gpio_num_t TOUCH_CS = GPIO_NUM_8;
constexpr gpio_num_t TOUCH_IRQ = GPIO_NUM_7;
constexpr spi_host_device_t TOUCH_HOST = SPI2_HOST;

constexpr uint8_t READ_X = 0xD0;
constexpr uint8_t READ_Y = 0x90;
constexpr int SAMPLE_COUNT = 5;

constexpr int RAW_X_TOP = 3550;
constexpr int RAW_X_BOTTOM = 450;
constexpr int RAW_Y_LEFT = 3760;
constexpr int RAW_Y_RIGHT = 270;
constexpr int SCREEN_WIDTH = 480;
constexpr int SCREEN_HEIGHT = 320;

const char* TAG = "Touch";

int16_t mapClamped(
    int value,
    int input_start,
    int input_end,
    int output_max
)
{
    int mapped =
        (value - input_start) * output_max /
        (input_end - input_start);

    if (mapped < 0) {
        return 0;
    }
    if (mapped > output_max) {
        return static_cast<int16_t>(output_max);
    }
    return static_cast<int16_t>(mapped);
}

} // namespace

Touch::Touch()
    : spi_(nullptr)
{
}

void Touch::init()
{
    gpio_config_t irq_config = {};
    irq_config.pin_bit_mask = 1ULL << TOUCH_IRQ;
    irq_config.mode = GPIO_MODE_INPUT;
    irq_config.pull_up_en = GPIO_PULLUP_ENABLE;
    irq_config.pull_down_en = GPIO_PULLDOWN_DISABLE;
    ESP_ERROR_CHECK(gpio_config(&irq_config));

    spi_device_interface_config_t device_config = {};
    device_config.clock_speed_hz = 2 * 1000 * 1000;
    device_config.mode = 0;
    device_config.spics_io_num = TOUCH_CS;
    device_config.queue_size = 1;

    spi_device_handle_t handle = nullptr;
    ESP_ERROR_CHECK(
        spi_bus_add_device(
            TOUCH_HOST,
            &device_config,
            &handle
        )
    );
    spi_ = handle;

    ESP_LOGI(
        TAG,
        "XPT2046 initialized: CS=%d IRQ=%d",
        TOUCH_CS,
        TOUCH_IRQ
    );
}

uint16_t Touch::readChannel(uint8_t command)
{
    uint8_t tx_data[3] = {command, 0, 0};
    uint8_t rx_data[3] = {};

    spi_transaction_t transaction = {};
    transaction.length = 24;
    transaction.tx_buffer = tx_data;
    transaction.rx_buffer = rx_data;

    ESP_ERROR_CHECK(
        spi_device_transmit(
            static_cast<spi_device_handle_t>(spi_),
            &transaction
        )
    );

    return static_cast<uint16_t>(
        ((rx_data[1] << 8) | rx_data[2]) >> 3
    );
}

bool Touch::readRaw(uint16_t& x, uint16_t& y)
{
    if (gpio_get_level(TOUCH_IRQ) != 0) {
        return false;
    }

    uint32_t x_total = 0;
    uint32_t y_total = 0;

    for (int sample = 0; sample < SAMPLE_COUNT; ++sample) {
        x_total += readChannel(READ_X);
        y_total += readChannel(READ_Y);
    }

    x = static_cast<uint16_t>(x_total / SAMPLE_COUNT);
    y = static_cast<uint16_t>(y_total / SAMPLE_COUNT);
    return true;
}

bool Touch::readScreen(int16_t& x, int16_t& y)
{
    uint16_t raw_x = 0;
    uint16_t raw_y = 0;
    if (!readRaw(raw_x, raw_y)) {
        return false;
    }

    mapRawToScreen(raw_x, raw_y, x, y);
    return true;
}

void Touch::mapRawToScreen(
    uint16_t raw_x,
    uint16_t raw_y,
    int16_t& x,
    int16_t& y
) const
{
    // The touch panel is rotated relative to the landscape display:
    // raw Y maps to screen X, and raw X maps to screen Y.
    x = mapClamped(
        raw_y,
        RAW_Y_LEFT,
        RAW_Y_RIGHT,
        SCREEN_WIDTH - 1
    );
    y = mapClamped(
        raw_x,
        RAW_X_TOP,
        RAW_X_BOTTOM,
        SCREEN_HEIGHT - 1
    );
}
