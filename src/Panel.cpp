// ST77922 over QSPI. The init sequence and pins come from Freenove's FNK0104N driver
// (Freenove_ESP32_S3_Display, Libraries/FNK0104N/TFT_eSPI ST77922.cpp); the transfer code is new.
//
// Every QSPI transaction starts with an 8-bit instruction and a 24-bit address that carries the
// register: 0x02 = register write on one line, 0x32 = pixel data on four lines.
#pragma GCC optimize("O2")  // the per-pixel rotation in pushRows is the hot loop

#include "Panel.h"

#include <driver/spi_master.h>
#include <esp_heap_caps.h>

namespace panel {
namespace {

constexpr int PIN_CS = 10;
constexpr int PIN_BL = 41;
constexpr int PIN_SCLK = 12;
constexpr int PIN_D0 = 11;
constexpr int PIN_D1 = 13;
constexpr int PIN_D2 = 14;
constexpr int PIN_D3 = 9;

constexpr int PHYS_W = 320;  // the panel is portrait
constexpr int PHYS_H = 480;
constexpr int CHUNK_ROWS = 24;  // physical rows per transfer: 320*24*2 = 15 KB of DMA memory
constexpr int BL_CHANNEL = 0;

spi_device_handle_t dev = nullptr;
uint16_t* chunk = nullptr;

struct InitCmd {
    uint8_t cmd;
    uint8_t len;
    uint16_t delayMs;
    uint8_t data[16];
};

const InitCmd INIT[] = {
    {0xF1, 1, 0, {0x00}},
    {0x60, 3, 0, {0x00, 0x00, 0x00}},
    {0x65, 1, 0, {0x80}},
    {0x79, 1, 0, {0x06}},
    {0x7B, 3, 0, {0x00, 0x08, 0x08}},
    {0x80, 11, 0, {0x55, 0x62, 0x2F, 0x17, 0xF0, 0x52, 0x70, 0xD2, 0x52, 0x62, 0xEA}},
    {0x81, 4, 0, {0x26, 0x52, 0x72, 0x27}},
    {0x84, 2, 0, {0x92, 0x25}},
    {0x87, 6, 0, {0x10, 0x10, 0x58, 0x00, 0x02, 0x3A}},
    {0x88, 15, 0, {0x00, 0x00, 0x2C, 0x10, 0x04, 0x00, 0x00, 0x00, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x06}},
    {0x89, 3, 0, {0x00, 0x00, 0x00}},
    {0x8A, 11, 0, {0x13, 0x00, 0x2C, 0x00, 0x00, 0x2C, 0x10, 0x10, 0x00, 0x3E, 0x19}},
    {0x8B, 9, 0, {0x15, 0xB1, 0xB1, 0x44, 0x96, 0x2C, 0x10, 0x97, 0x8E}},
    {0x8C, 13, 0, {0x1D, 0xB1, 0xB1, 0x44, 0x96, 0x2C, 0x10, 0x50, 0x0F, 0x01, 0xC5, 0x12, 0x09}},
    {0x8D, 1, 0, {0x0C}},
    {0x8E, 6, 0, {0x33, 0x01, 0x0C, 0x13, 0x01, 0x01}},
    {0xB3, 2, 0, {0x00, 0x30}},
    {0xF1, 1, 0, {0x00}},
    {0x71, 1, 0, {0xD0}},
    {0x66, 2, 0, {0x02, 0x3F}},
    {0xBE, 3, 0, {0x26, 0x00, 0x9D}},
    {0x70, 12, 0, {0x01, 0xA0, 0x11, 0x40, 0xE0, 0x00, 0x11, 0x69, 0x11, 0x00, 0x00, 0x1A}},
    {0x90, 9, 0, {0x04, 0x04, 0x55, 0x74, 0x00, 0x40, 0x43, 0x27, 0x27}},
    {0x91, 9, 0, {0x04, 0x04, 0x55, 0x75, 0x00, 0x40, 0x42, 0x27, 0x27}},
    {0x92, 10, 0, {0x04, 0x44, 0x55, 0xC0, 0x06, 0x00, 0x07, 0x05, 0x90, 0x27}},
    {0x93, 10, 0, {0x04, 0x43, 0x11, 0x00, 0x00, 0x00, 0x00, 0x05, 0x90, 0x27}},
    {0x94, 6, 0, {0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
    {0x95, 5, 0, {0x96, 0x16, 0x00, 0x00, 0xFF}},
    {0x96, 12, 0, {0x44, 0x53, 0x03, 0x12, 0x23, 0x24, 0x06, 0x05, 0x94, 0x27, 0x00, 0x44}},
    {0x97, 12, 0, {0x44, 0x53, 0x47, 0x56, 0x20, 0x20, 0x02, 0x01, 0x94, 0x27, 0x00, 0x44}},
    {0xBA, 5, 0, {0x55, 0x94, 0x2D, 0x94, 0x27}},
    {0x9A, 7, 0, {0x40, 0x00, 0x06, 0x00, 0x00, 0x00, 0x00}},
    {0x9B, 7, 0, {0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x00}},
    {0x9C, 13, 0, {0x5C, 0x12, 0x00, 0x00, 0x10, 0x12, 0x00, 0x00, 0x10, 0x02, 0x00, 0x00, 0x00}},
    {0x9D, 8, 0, {0x8A, 0x51, 0x00, 0x00, 0x00, 0x80, 0x1E, 0x01}},
    {0x9E, 7, 0, {0x51, 0x00, 0x00, 0x00, 0x80, 0x1E, 0x01}},
    {0xB4, 12, 0, {0x1D, 0x1C, 0x1E, 0x0B, 0x14, 0x02, 0x13, 0x09, 0x1E, 0x00, 0x1E, 0x10}},
    {0xB5, 12, 0, {0x1D, 0x1C, 0x1E, 0x0A, 0x15, 0x03, 0x11, 0x08, 0x1E, 0x01, 0x1E, 0x12}},
    {0xB6, 7, 0, {0x77, 0x77, 0x00, 0x0A, 0xFF, 0x0A, 0xFF}},
    {0x86, 14, 0, {0xCD, 0x04, 0xB1, 0x02, 0x58, 0x12, 0x58, 0x0C, 0x13, 0x01, 0xA5, 0x00, 0xA5, 0xA5}},
    {0xB7, 16, 0, {0x07, 0x0A, 0x0E, 0x06, 0x05, 0x03, 0x2B, 0x03, 0x03, 0x42, 0x07, 0x10, 0x10, 0x2E, 0x3F, 0x0D}},
    {0xB8, 16, 0, {0x07, 0x0A, 0x0D, 0x05, 0x05, 0x02, 0x2B, 0x02, 0x03, 0x42, 0x06, 0x10, 0x0F, 0x2E, 0x3F, 0x0D}},
    {0xB9, 2, 0, {0x23, 0x23}},
    {0xBF, 6, 0, {0x10, 0x14, 0x14, 0x0B, 0x0B, 0x0B}},
    {0xF2, 1, 0, {0x00}},
    {0x73, 5, 0, {0x04, 0xDA, 0x12, 0x54, 0x47}},
    {0x77, 5, 0, {0x6B, 0x5B, 0xFD, 0xC3, 0xC5}},
    {0x7A, 2, 0, {0x15, 0x27}},
    {0x7B, 2, 0, {0x04, 0x57}},
    {0x7E, 2, 0, {0x01, 0x0E}},
    {0xBF, 1, 0, {0x36}},
    {0xE3, 2, 0, {0x40, 0x40}},
    {0xF0, 1, 0, {0x00}},
    {0xD0, 1, 0, {0x00}},
    {0x2A, 4, 0, {0x00, 0x00, 0x01, 0x3F}},
    {0x2B, 4, 0, {0x00, 0x00, 0x01, 0xDF}},
    {0x21, 0, 0, {}},     // inversion on (IPS)
    {0x11, 0, 120, {}},   // sleep out
    {0x29, 0, 0, {}},     // display on
    {0x2C, 0, 0, {}},
    {0x3A, 1, 0, {0x01}},
    {0x36, 1, 0, {0x00}},  // portrait, no mirroring: rotation is done in push()
    {0x35, 1, 20, {0x01}},
};

void writeReg(uint8_t reg, const uint8_t* data, size_t len) {
    spi_transaction_ext_t t = {};
    t.base.flags = SPI_TRANS_VARIABLE_CMD | SPI_TRANS_VARIABLE_ADDR;
    t.base.cmd = 0x02;
    t.base.addr = (uint32_t)reg << 8;
    t.command_bits = 8;
    t.address_bits = 24;
    t.base.tx_buffer = len ? data : nullptr;
    t.base.length = 8 * len;
    spi_device_polling_transmit(dev, (spi_transaction_t*)&t);
}

void setWindow(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1) {  // inclusive
    const uint8_t xs[] = {(uint8_t)(x0 >> 8), (uint8_t)x0, (uint8_t)(x1 >> 8), (uint8_t)x1};
    const uint8_t ys[] = {(uint8_t)(y0 >> 8), (uint8_t)y0, (uint8_t)(y1 >> 8), (uint8_t)y1};
    writeReg(0x2A, xs, 4);
    writeReg(0x2B, ys, 4);
}

void writePixels(const uint16_t* px, size_t count, bool first) {
    spi_transaction_ext_t t = {};
    t.base.flags = SPI_TRANS_MODE_QIO | SPI_TRANS_VARIABLE_CMD | SPI_TRANS_VARIABLE_ADDR;
    t.base.cmd = 0x32;
    t.base.addr = (uint32_t)(first ? 0x2C : 0x3C) << 8;  // memory write, then memory write continue
    t.command_bits = 8;
    t.address_bits = 24;
    t.base.tx_buffer = px;
    t.base.length = count * 16;
    spi_device_polling_transmit(dev, (spi_transaction_t*)&t);
}

}  // namespace

void begin() {
    ledcSetup(BL_CHANNEL, 5000, 8);
    ledcAttachPin(PIN_BL, BL_CHANNEL);
    ledcWrite(BL_CHANNEL, 0);

    spi_bus_config_t bus = {};
    bus.data0_io_num = PIN_D0;
    bus.data1_io_num = PIN_D1;
    bus.sclk_io_num = PIN_SCLK;
    bus.data2_io_num = PIN_D2;
    bus.data3_io_num = PIN_D3;
    bus.max_transfer_sz = PHYS_W * CHUNK_ROWS * 2 + 16;
    bus.flags = SPICOMMON_BUSFLAG_MASTER | SPICOMMON_BUSFLAG_QUAD;
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO));

    spi_device_interface_config_t cfg = {};
    cfg.mode = 0;
    cfg.clock_speed_hz = 80 * 1000 * 1000;
    cfg.spics_io_num = PIN_CS;
    cfg.flags = SPI_DEVICE_HALFDUPLEX;
    cfg.queue_size = 4;
    ESP_ERROR_CHECK(spi_bus_add_device(SPI2_HOST, &cfg, &dev));

    chunk = (uint16_t*)heap_caps_malloc(PHYS_W * CHUNK_ROWS * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);

    for (const InitCmd& c : INIT) {
        writeReg(c.cmd, c.data, c.len);
        if (c.delayMs) delay(c.delayMs);
    }
}

namespace {
// Sends physical rows py0..py1 at full width. The ST77922 garbles windows narrower than the
// panel (rows land at the wrong stride), so partial updates are always whole physical rows.
void pushRows(const uint16_t* frame, int py0, int py1, bool flip180) {
    setWindow(0, py0, PHYS_W - 1, py1);
    for (int r0 = py0; r0 <= py1; r0 += CHUNK_ROWS) {
        const int r1 = min(py1, r0 + CHUNK_ROWS - 1);
        uint16_t* out = chunk;
        for (int py = r0; py <= r1; py++) {
            for (int px = 0; px < PHYS_W; px++) {
                // Landscape (lx, ly) -> portrait (px, py): px = 319 - ly, py = lx; or the 180-degree turn.
                const int lx = flip180 ? (PHYS_H - 1 - py) : py;
                const int ly = flip180 ? px : (PHYS_W - 1 - px);
                const uint16_t c = frame[ly * WIDTH + lx];
                *out++ = (uint16_t)((c >> 8) | (c << 8));  // the panel takes big-endian RGB565
            }
        }
        writePixels(chunk, (size_t)PHYS_W * (r1 - r0 + 1), r0 == py0);
    }
}
}  // namespace

void push(const uint16_t* frame, bool flip180) {
    if (dev == nullptr || chunk == nullptr) return;
    pushRows(frame, 0, PHYS_H - 1, flip180);
}

void pushRegion(const uint16_t* frame, int16_t x, int16_t y, int16_t w, int16_t h, bool flip180) {
    (void)y;
    (void)h;  // a landscape column span is a band of physical rows; the full width is sent
    if (dev == nullptr || chunk == nullptr || w <= 0) return;
    if (x < 0) { w += x; x = 0; }
    if (x + w > PHYS_H) w = PHYS_H - x;
    if (w <= 0) return;
    if (flip180) pushRows(frame, PHYS_H - x - w, PHYS_H - 1 - x, flip180);
    else pushRows(frame, x, x + w - 1, flip180);
}

void setBrightness(uint8_t percent) {
    if (percent > 100) percent = 100;
    ledcWrite(BL_CHANNEL, (uint32_t)percent * 255 / 100);
}

}  // namespace panel
