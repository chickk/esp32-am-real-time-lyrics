#pragma once

#include <cstdint>

// Public interface for the ILI9488 display driver.

class Display {
public:
    Display();

    void init();

    void fill(
        uint8_t r,
        uint8_t g,
        uint8_t b
    );

    void drawPixel(
    int x,
    int y,
    uint8_t r,
    uint8_t g,
    uint8_t b
    );

    void fillRect(
        int x,
        int y,
        int width,
        int height,
        uint8_t r,
        uint8_t g,
        uint8_t b
    );

    void drawRgb565(
        int x,
        int y,
        int width,
        int height,
        const uint16_t* pixels
    );

    void drawText(
        int x,
        int y,
        const char* text,
        uint8_t r,
        uint8_t g,
        uint8_t b
    );

private:
    void reset();

    void sendCommand(uint8_t cmd);

    void sendData(
        const uint8_t* data,
        int length
    );

    void setWindow(
        uint16_t x0,
        uint16_t y0,
        uint16_t x1,
        uint16_t y1
    );

    void initILI9488();

private:
    void* spi_;
};
