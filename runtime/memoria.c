// Mapas de memoria del ARM9 y del ARM7. La RAM principal tiene camino rápido
// en cpu.h; aquí va todo lo demás.
#include "ds.h"
#include "video.h"
#include <stdio.h>
#include <stdlib.h>

uint8_t g_main[0x400000];
uint8_t g_itcm[0x8000];
uint8_t g_dtcm[0x4000];
uint32_t g_dtcm_base = 0x027E0000;

static struct {
    uint8_t comp[0x8000];      // Shared WRAM (32 KB)
    uint8_t arm7[0x10000];     // ARM7 private WRAM (64 KB), contiguous after shared WRAM
} wram_blk;
#define wram_comp wram_blk.comp
#define wram7 wram_blk.arm7
static uint8_t vram7[0x40000];         // VRAM C/D mapped to ARM7
static uint8_t wifi[0x10000];          // Wi-Fi registers/RAM

// Mitad de la WRAM compartida que ve cada procesador según WRAMCNT
static uint8_t *wram_arm9(uint32_t a) {
    switch (g_wramcnt & 3) {
    case 0: return wram_comp + (a & 0x7FFF);
    case 1: return wram_comp + 0x4000 + (a & 0x3FFF);
    case 2: return wram_comp + (a & 0x3FFF);
    }
    return NULL;
}
static uint8_t *wram_arm7(uint32_t a) {
    switch (g_wramcnt & 3) {
    case 1: return wram_comp + (a & 0x3FFF);
    case 2: return wram_comp + 0x4000 + (a & 0x3FFF);
    case 3: return wram_comp + (a & 0x7FFF);
    }
    return wram7 + (a & 0xFFFF);  // sin WRAM compartida: espejo de la suya
}

// On real NDS hardware, 0x02000000..0x02FFFFFF mirrors the 4 MB Main RAM.
// NitroSDK 5.x (PTA) uses 0x02FFF000..0x02FFFFFF for HW_ROM_HEADER_BUF and shared RAM.
uint8_t g_extra[0x200000];
#define RAM_O_EXTRA(a) (g_main + ((a) & 0x3FFFFF))

// ---- ARM9 --------------------------------------------------------------------
static uint8_t *ptr9(uint32_t a) {
    if ((uint32_t)(a - g_dtcm_base) < 0x4000) return g_dtcm + (a - g_dtcm_base);
    switch (a >> 24) {
    case 0x00: case 0x01: return g_itcm + (a & 0x7FFF);
    case 0x02: return RAM_O_EXTRA(a);
    case 0x03: return wram_arm9(a);
    case 0x05: return g_paleta + (a & 0x7FF);
    case 0x06: return vram_ptr9(a);   // según los bancos asignados (video.c)
    case 0x07: return g_oam + (a & 0x7FF);
    }
    return NULL;
}

static uint32_t lee9(uint32_t a, int n) {
    uint8_t *p = ptr9(a);
    if (p) { uint32_t v = 0; memcpy(&v, p, n); return v; }
    if ((a >> 24) == 4) return io9_rd(a, n);
    return 0;
}
// depuración: escrituras a VRAM perdidas (sin banco en esa dirección)
static uint32_t vram_perdidas, vram_perdida_min = 0xFFFFFFFF, vram_perdida_max;
void vram_depura(void) {
    if (vram_perdidas)
        fprintf(stderr, "    escrituras a VRAM perdidas: %u (de %08X a %08X)\n", vram_perdidas, vram_perdida_min,
                vram_perdida_max);
}

static void escribe9(uint32_t a, uint32_t v, int n) {
    uint8_t *p = ptr9(a);
    static int vigila = -1;  // DEPURACIÓN (MKDS_VIGILA_IRQ): quién escribe en la tabla de interrupciones (DTCM+8)
    if (vigila < 0) vigila = getenv("MKDS_VIGILA_IRQ") != NULL;
    if (vigila && a - g_dtcm_base - 8 < 0x58u && v && v - 0x01FF8000u >= 0x00188000u) {  // valores que no son código
        static int veces;
        uint32_t ds_arm9_reg(int r);
        if (veces++ < 300)
            fprintf(stderr, "[vigila] escribe %08X = %08X (%d) en %08X, lr %08X\n", a, v, n, ds_arm9_reg(16), ds_arm9_reg(14));
    }
    if (p) { memcpy(p, &v, n); return; }
    if ((a >> 24) == 4) { io9_wr(a, v, n); return; }
    if ((a >> 24) == 6) {
        vram_perdidas++;
        if (a < vram_perdida_min) vram_perdida_min = a;
        if (a > vram_perdida_max) vram_perdida_max = a;
    }
}

uint32_t mem_rd8(uint32_t a) { return lee9(a, 1); }
uint32_t mem_rd16(uint32_t a) { return lee9(a, 2); }
uint32_t mem_rd32(uint32_t a) { return lee9(a, 4); }
void mem_wr8(uint32_t a, uint32_t v) { escribe9(a, v, 1); }
void mem_wr16(uint32_t a, uint32_t v) { escribe9(a, v, 2); }
void mem_wr32(uint32_t a, uint32_t v) { escribe9(a, v, 4); }

// ---- ARM7 --------------------------------------------------------------------
static uint8_t *ptr7(uint32_t a) {
    switch (a >> 24) {
    case 0x02: return RAM_O_EXTRA(a);
    case 0x03: return a >= 0x03800000 ? wram7 + (a & 0xFFFF) : wram_arm7(a);
    case 0x04: return a >= 0x04800000 ? wifi + (a & 0xFFFF) : NULL;
    case 0x06: return vram7 + (a & 0x3FFFF);
    }
    return NULL;
}

static uint32_t lee7(uint32_t a, int n) {
    uint8_t *p = ptr7(a);
    if (p) { uint32_t v = 0; memcpy(&v, p, n); return v; }
    if ((a >> 24) == 4) return io7_rd(a, n);
    return 0;
}
static void escribe7(uint32_t a, uint32_t v, int n) {
    uint8_t *p = ptr7(a);
    if (p) { memcpy(p, &v, n); return; }
    if ((a >> 24) == 4) io7_wr(a, v, n);
}

uint32_t mem7_rd8(uint32_t a) { return lee7(a, 1); }
uint32_t mem7_rd16(uint32_t a) { return lee7(a, 2); }
uint32_t mem7_rd32(uint32_t a) { return lee7(a, 4); }
void mem7_wr8(uint32_t a, uint32_t v) { escribe7(a, v, 1); }
void mem7_wr16(uint32_t a, uint32_t v) { escribe7(a, v, 2); }
void mem7_wr32(uint32_t a, uint32_t v) { escribe7(a, v, 4); }
