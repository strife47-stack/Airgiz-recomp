#pragma once
#include <stdint.h>

/* GPU (phase 3 turns these commands into real drawing) */
void gpu_gp0(uint32_t w);
void gpu_gp1(uint32_t w);
uint32_t gpu_read(void);
uint32_t gpu_status(uint32_t frame);
void gpu_vblank(void);

/* MDEC movie decoder */
void mdec_init(void);
void mdec_write_data(uint32_t w);
uint32_t mdec_read_data(void);
uint32_t mdec_available(void);
int mdec_busy(void);
void mdec_write_control(uint32_t v);
uint32_t mdec_status(void);

/* CD-ROM controller */
uint8_t cd_read(int reg);
void cd_write(int reg, uint8_t v);
void cd_dma(uint8_t *dst, uint32_t bytes);
void cd_tick(uint64_t now_ns);

/* Controllers / memory card port */
uint32_t pad_read(int reg, int size);
void pad_write(int reg, uint32_t v, int size);

/* Sound */
uint32_t spu_read(uint32_t addr, int size);
void spu_write(uint32_t addr, uint32_t v, int size);
void spu_dma(uint8_t *mem, uint32_t bytes, int to_spu);
void spu_render(int16_t *out, int frames);
void spu_xa_sector(const uint8_t *raw);

/* Disc image */
int disc_open(const char *path);
int disc_read_raw(uint32_t lba, uint8_t *out);
int disc_read_data(uint32_t lba, uint8_t *out);
int disc_find(const char *path, uint32_t *lba, uint32_t *size);
uint32_t disc_load_file(const char *path, uint8_t *dst, uint32_t max);

uint64_t psx_now_ns(void);
void psx_raise_irq(int n);
