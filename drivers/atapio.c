//
// Created by Erik on 13/12/2026.
//

#include "atapio.h"

/* Port I/O (same declarations kernel.c uses) */
extern char read_port(unsigned short port);
extern unsigned short read_port16(unsigned short port);
extern void write_port(unsigned short port, unsigned char data);
extern void write_port16(unsigned short port, unsigned short data);

void ata_read_sector(uint32_t lba, uint16_t *buf)
{
    uint8_t lba0 = lba         & 0xFF;
    uint8_t lba1 = (lba >> 8)  & 0xFF;
    uint8_t lba2 = (lba >> 16) & 0xFF;
    uint8_t lba3 = (lba >> 24) & 0x0F;
    uint8_t status;

    do {
        status = read_port(0x1F7);
    } while (status & 0x80);  // Wait while busy

    write_port(0x1F6, 0xE0);
    write_port(0x1F2, 1);
    write_port(0x1F3, lba0);
    write_port(0x1F4, lba1);
    write_port(0x1F5, lba2);
    write_port(0x1F6, 0xE0 | lba3);
    write_port(0x1F7, 0x20);  // READ SECTORS

    do {
        status = read_port(0x1F7);
    } while ((status & 0x80) || !(status & 0x08));

    for (int i = 0; i < 256; i++) {
        buf[i] = read_port16(0x1F0);
    }
}

void ata_write_sector(uint32_t lba, const uint16_t *buf)
{
    uint8_t lba0 = lba         & 0xFF;
    uint8_t lba1 = (lba >> 8)  & 0xFF;
    uint8_t lba2 = (lba >> 16) & 0xFF;
    uint8_t lba3 = (lba >> 24) & 0x0F;
    uint8_t status;

    do {
        status = read_port(0x1F7);
    } while (status & 0x80);  // Wait while busy

    write_port(0x1F6, 0xE0);
    write_port(0x1F2, 1);
    write_port(0x1F3, lba0);
    write_port(0x1F4, lba1);
    write_port(0x1F5, lba2);
    write_port(0x1F6, 0xE0 | lba3);
    write_port(0x1F7, 0x30);  // WRITE SECTORS

    do {
        status = read_port(0x1F7);
    } while ((status & 0x80) || !(status & 0x08));

    for (int i = 0; i < 256; i++) {
        write_port16(0x1F0, buf[i]);
    }

    do {
        status = read_port(0x1F7);
    } while (status & 0x80);

    write_port(0x1F7, 0xE7);  // CACHE FLUSH

    do {
        status = read_port(0x1F7);
    } while (status & 0x80);
}
