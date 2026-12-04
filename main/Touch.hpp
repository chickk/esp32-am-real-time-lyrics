#pragma once

#include <cstdint>

class Touch {
public:
    Touch();

    void init();

    bool readRaw(
        uint16_t& x,
        uint16_t& y
    );

    bool readScreen(
        int16_t& x,
        int16_t& y
    );

    void mapRawToScreen(
        uint16_t raw_x,
        uint16_t raw_y,
        int16_t& x,
        int16_t& y
    ) const;

private:
    uint16_t readChannel(uint8_t command);

    void* spi_;
};
