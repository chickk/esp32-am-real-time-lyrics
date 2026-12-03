#include "Display.hpp"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "driver/gpio.h"
#include "driver/spi_master.h"

#include "esp_err.h"
#include "esp_log.h"

namespace {

constexpr gpio_num_t TFT_CS   = GPIO_NUM_10;
constexpr gpio_num_t TFT_RST  = GPIO_NUM_14;
constexpr gpio_num_t TFT_DC   = GPIO_NUM_9;
constexpr gpio_num_t TFT_MOSI = GPIO_NUM_11;
constexpr gpio_num_t TFT_SCLK = GPIO_NUM_12;
constexpr gpio_num_t TFT_MISO = GPIO_NUM_13;

constexpr int LCD_WIDTH  = 480;
constexpr int LCD_HEIGHT = 320;

constexpr spi_host_device_t LCD_HOST = SPI2_HOST;

const char* TAG = "Display";

} // namespace


Display::Display()
    : spi_(nullptr)
{
}


void Display::init()
{
    ESP_LOGI(TAG, "Initializing display");

    // -------------------------
    // Configure DC and RESET
    // -------------------------
    gpio_config_t ioConfig = {};

    ioConfig.pin_bit_mask =
        (1ULL << TFT_DC) |
        (1ULL << TFT_RST);

    ioConfig.mode = GPIO_MODE_OUTPUT;

    ESP_ERROR_CHECK(
        gpio_config(&ioConfig)
    );


    // -------------------------
    // Configure SPI bus
    // -------------------------
    spi_bus_config_t busConfig = {};

    busConfig.mosi_io_num = TFT_MOSI;
    busConfig.miso_io_num = TFT_MISO;
    busConfig.sclk_io_num = TFT_SCLK;

    busConfig.quadwp_io_num = -1;
    busConfig.quadhd_io_num = -1;

    busConfig.max_transfer_sz =
        LCD_WIDTH * 3;

    ESP_ERROR_CHECK(
        spi_bus_initialize(
            LCD_HOST,
            &busConfig,
            SPI_DMA_CH_AUTO
        )
    );


    // -------------------------
    // Configure TFT device
    // -------------------------
    spi_device_interface_config_t deviceConfig = {};

    deviceConfig.clock_speed_hz =
        10 * 1000 * 1000;

    deviceConfig.mode = 0;

    deviceConfig.spics_io_num =
        TFT_CS;

    deviceConfig.queue_size = 7;


    spi_device_handle_t spiHandle;

    ESP_ERROR_CHECK(
        spi_bus_add_device(
            LCD_HOST,
            &deviceConfig,
            &spiHandle
        )
    );

    spi_ = spiHandle;


    // -------------------------
    // Initialize ILI9488
    // -------------------------
    initILI9488();

    ESP_LOGI(TAG, "Display initialized");
}


void Display::reset()
{
    gpio_set_level(
        TFT_RST,
        0
    );

    vTaskDelay(
        pdMS_TO_TICKS(20)
    );

    gpio_set_level(
        TFT_RST,
        1
    );

    vTaskDelay(
        pdMS_TO_TICKS(120)
    );
}


void Display::sendCommand(uint8_t cmd)
{
    // DC LOW = command
    gpio_set_level(
        TFT_DC,
        0
    );

    spi_transaction_t transaction = {};

    transaction.length = 8;
    transaction.tx_buffer = &cmd;

    auto spiHandle =
        static_cast<spi_device_handle_t>(
            spi_
        );

    ESP_ERROR_CHECK(
        spi_device_transmit(
            spiHandle,
            &transaction
        )
    );
}


void Display::sendData(
    const uint8_t* data,
    int length
)
{
    if (length <= 0) {
        return;
    }

    // DC HIGH = data
    gpio_set_level(
        TFT_DC,
        1
    );

    spi_transaction_t transaction = {};

    transaction.length =
        length * 8;

    transaction.tx_buffer =
        data;

    auto spiHandle =
        static_cast<spi_device_handle_t>(
            spi_
        );

    ESP_ERROR_CHECK(
        spi_device_transmit(
            spiHandle,
            &transaction
        )
    );
}


void Display::initILI9488()
{
    ESP_LOGI(TAG, "Resetting ILI9488");

    reset();


    // -------------------------
    // Software Reset
    // -------------------------
    sendCommand(0x01);

    vTaskDelay(
        pdMS_TO_TICKS(150)
    );


    // -------------------------
    // Positive Gamma Control
    // -------------------------
    {
        uint8_t data[] = {
            0x00, 0x03, 0x09, 0x08,
            0x16, 0x0A, 0x3F, 0x78,
            0x4C, 0x09, 0x0A, 0x08,
            0x16, 0x1A, 0x0F
        };

        sendCommand(0xE0);

        sendData(
            data,
            sizeof(data)
        );
    }


    // -------------------------
    // Negative Gamma Control
    // -------------------------
    {
        uint8_t data[] = {
            0x00, 0x16, 0x19, 0x03,
            0x0F, 0x05, 0x32, 0x45,
            0x46, 0x04, 0x0E, 0x0D,
            0x35, 0x37, 0x0F
        };

        sendCommand(0xE1);

        sendData(
            data,
            sizeof(data)
        );
    }


    // -------------------------
    // Power Control 1
    // -------------------------
    {
        uint8_t data[] = {
            0x17,
            0x15
        };

        sendCommand(0xC0);

        sendData(
            data,
            sizeof(data)
        );
    }


    // -------------------------
    // Power Control 2
    // -------------------------
    {
        uint8_t data[] = {
            0x41
        };

        sendCommand(0xC1);

        sendData(
            data,
            sizeof(data)
        );
    }


    // -------------------------
    // VCOM Control
    // -------------------------
    {
        uint8_t data[] = {
            0x00,
            0x12,
            0x80
        };

        sendCommand(0xC5);

        sendData(
            data,
            sizeof(data)
        );
    }


    // -------------------------
    // Memory Access Control
    // -------------------------
    {
        uint8_t data[] = {
            0x28
        };

        sendCommand(0x36);

        sendData(
            data,
            sizeof(data)
        );
    }


    // -------------------------
    // Pixel Format
    // 0x66 = RGB666
    // -------------------------
    {
        uint8_t data[] = {
            0x66
        };

        sendCommand(0x3A);

        sendData(
            data,
            sizeof(data)
        );
    }


    // -------------------------
    // Interface Mode Control
    // -------------------------
    {
        uint8_t data[] = {
            0x00
        };

        sendCommand(0xB0);

        sendData(
            data,
            sizeof(data)
        );
    }


    // -------------------------
    // Frame Rate Control
    // -------------------------
    {
        uint8_t data[] = {
            0xA0
        };

        sendCommand(0xB1);

        sendData(
            data,
            sizeof(data)
        );
    }


    // -------------------------
    // Display Inversion Control
    // -------------------------
    {
        uint8_t data[] = {
            0x02
        };

        sendCommand(0xB4);

        sendData(
            data,
            sizeof(data)
        );
    }


    // -------------------------
    // Display Function Control
    // -------------------------
    {
        uint8_t data[] = {
            0x02,
            0x02,
            0x3B
        };

        sendCommand(0xB6);

        sendData(
            data,
            sizeof(data)
        );
    }


    // -------------------------
    // Adjust Control 3
    // -------------------------
    {
        uint8_t data[] = {
            0xA9,
            0x51,
            0x2C,
            0x82
        };

        sendCommand(0xF7);

        sendData(
            data,
            sizeof(data)
        );
    }


    // -------------------------
    // Sleep Out
    // -------------------------
    sendCommand(0x11);

    vTaskDelay(
        pdMS_TO_TICKS(150)
    );


    // -------------------------
    // Display ON
    // -------------------------
    sendCommand(0x29);

    vTaskDelay(
        pdMS_TO_TICKS(50)
    );
}

// Select the display drawing region.
void Display::setWindow(
    uint16_t x0,
    uint16_t y0,
    uint16_t x1,
    uint16_t y1
)
{
    uint8_t data[4];


    // -------------------------
    // Column Address Set
    // -------------------------
    sendCommand(0x2A);

    data[0] =
        x0 >> 8;

    data[1] =
        x0 & 0xFF;

    data[2] =
        x1 >> 8;

    data[3] =
        x1 & 0xFF;

    sendData(
        data,
        4
    );


    // -------------------------
    // Page / Row Address Set
    // -------------------------
    sendCommand(0x2B);

    data[0] =
        y0 >> 8;

    data[1] =
        y0 & 0xFF;

    data[2] =
        y1 >> 8;

    data[3] =
        y1 & 0xFF;

    sendData(
        data,
        4
    );


    // -------------------------
    // Memory Write
    // -------------------------
    sendCommand(0x2C);
}


void Display::fill(
    uint8_t r,
    uint8_t g,
    uint8_t b
)
{
    setWindow(
        0,
        0,
        LCD_WIDTH - 1,
        LCD_HEIGHT - 1
    );


    // One horizontal row:
    // 480 pixels * 3 bytes RGB
    static uint8_t line[
        LCD_WIDTH * 3
    ];


    // Build one complete row
    for (
        int x = 0;
        x < LCD_WIDTH;
        ++x
    )
    {
        line[x * 3] =
            r;

        line[x * 3 + 1] =
            g;

        line[x * 3 + 2] =
            b;
    }


    auto spiHandle =
        static_cast<spi_device_handle_t>(
            spi_
        );


    // Pixel data = data mode
    gpio_set_level(
        TFT_DC,
        1
    );


    // Send the same row 320 times
    for (
        int y = 0;
        y < LCD_HEIGHT;
        ++y
    )
    {
        spi_transaction_t transaction = {};

        transaction.length =
            sizeof(line) * 8;

        transaction.tx_buffer =
            line;

        ESP_ERROR_CHECK(
            spi_device_transmit(
                spiHandle,
                &transaction
            )
        );
    }
}

void Display::drawPixel(
    int x,
    int y,
    uint8_t r,
    uint8_t g,
    uint8_t b)
{
    // Skip pixels outside the display bounds.
    if (x < 0 || x >= LCD_WIDTH || y < 0 || y >= LCD_HEIGHT) {
        return;
    }

    // Restrict the next write to this pixel.
    setWindow(x, y, x, y);

    // The ILI9488 uses RGB666 in SPI mode.
    uint8_t pixel[3] = {
        r,
        g,
        b
    };

    sendData(
        pixel,
        sizeof(pixel)
    );
}

// Select a region and fill it with a solid color.
// (x, y) is the top-left corner of the rectangle.
// width and height specify the rectangle dimensions.
void Display::fillRect(
        int x,
        int y,
        int width,
        int height,
        uint8_t r,
        uint8_t g,
        uint8_t b
    )
{
    if (width <= 0 || height <= 0) {
        return;
    }

    // Return when the rectangle starts outside the display.
    if (x >= LCD_WIDTH || y >= LCD_HEIGHT) {
        return;
    }

    if (x < 0) {
        width += x; // Remove the portion that lies left of the display.
        x = 0; // Clamp x before passing it to setWindow().
    }

    if (y < 0) {
        height += y;
        y = 0;
    }

    // Clip the rectangle at the right edge.
    if (x + width > LCD_WIDTH) {
        width = LCD_WIDTH - x;
    }

    // Clip the rectangle at the bottom edge.
    if (y + height > LCD_HEIGHT) {
        height = LCD_HEIGHT - y;
    }

    if (width <= 0 || height <= 0) {
        return;
    }

    setWindow(
        x,
        y,
        x + width - 1,
        y + height - 1
    );

    // One display row contains up to 480 pixels at 3 bytes per pixel.
    static uint8_t line[480 * 3];

    for (int i = 0; i < width; ++i) {
        line[i * 3]     = r;
        line[i * 3 + 1] = g;
        line[i * 3 + 2] = b;
    }

    for (int row = 0; row < height; ++row) {
        sendData(
            line,
            width * 3
        );
    }
}

void Display::drawRgb565(
    int x,
    int y,
    int width,
    int height,
    const uint16_t* pixels
)
{
    if (pixels == nullptr || width <= 0 || height <= 0) {
        return;
    }

    setWindow(x, y, x + width - 1, y + height - 1);

    static uint8_t line[LCD_WIDTH * 3];

    for (int row = 0; row < height; ++row) {
        for (int column = 0; column < width; ++column) {
            const uint16_t pixel = pixels[row * width + column];
            line[column * 3] = static_cast<uint8_t>(
                ((pixel >> 11) & 0x1F) * 255 / 31
            );
            line[column * 3 + 1] = static_cast<uint8_t>(
                ((pixel >> 5) & 0x3F) * 255 / 63
            );
            line[column * 3 + 2] = static_cast<uint8_t>(
                (pixel & 0x1F) * 255 / 31
            );
        }

        sendData(line, width * 3);
    }
}
