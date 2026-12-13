//
// Created by Erik on 13/12/2026.
//

#ifndef OSATTEMPT_ATAPIO_H
#define OSATTEMPT_ATAPIO_H

#include <stdint.h>

/* Read/write one 512-byte sector (256 words) at a 28-bit LBA */
void ata_read_sector(uint32_t lba, uint16_t *buf);
void ata_write_sector(uint32_t lba, const uint16_t *buf);

#endif //OSATTEMPT_ATAPIO_H
