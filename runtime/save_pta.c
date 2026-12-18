// Native Save Backup Handler for Learn with Pokemon: Typing Adventure (EUR / UZPP).
//
// On original hardware, UZPP stores its 4 save slots (0xFD8 bytes each, at 0x1000-byte stride)
// inside the Broadcom BCM2070 Bluetooth chip's flash memory over AUXSPI.
// Here we persist them directly to `save.sav` (256 KB, zero-initialized on first launch).
#include "ds.h"
#include "save_pta.h"
#include <stdio.h>
#include <string.h>

#define PTA_SAVE_FILE       "save.sav"
#define PTA_SAVE_SIZE       0x40000u   // 256 KB (matches initial.sav)
#define PTA_SLOT_COUNT      4
#define PTA_SLOT_STRIDE     0x1000u
#define PTA_SLOT_LEN        0xFD8u
#define PTA_BACKUP_CTX_REF  0x020C30DCu // pointer to backupCtx (from EUR 0x02002B80)
#define PTA_BACKUP_GET_BUF  0x0201A5B9u // Thumb backupGetBuffer(slotCtx + 12, 0)

static uint8_t g_save_data[PTA_SAVE_SIZE];
static int g_save_loaded;
static int g_backup_ready;

void pta_save_init(void) {
    memset(g_save_data, 0, sizeof(g_save_data));  // UZPP expects zero-filled initial save!
    FILE *f = fopen(PTA_SAVE_FILE, "rb");
    if (f) {
        size_t n = fread(g_save_data, 1, sizeof(g_save_data), f);
        fclose(f);
        fprintf(stderr, "[save] loaded %zu bytes from %s\n", n, PTA_SAVE_FILE);
    } else {
        fprintf(stderr, "[save] initialized fresh save buffer (%s)\n", PTA_SAVE_FILE);
    }
    g_save_loaded = 1;
}

static void pta_save_flush(void) {
    FILE *f = fopen(PTA_SAVE_FILE, "wb");
    if (!f) {
        perror("[save] failed to write " PTA_SAVE_FILE);
        return;
    }
    fwrite(g_save_data, 1, sizeof(g_save_data), f);
    fclose(f);
}

static uint32_t call_backup_get_buffer(Cpu *c, uint32_t slot_ctx_plus_12) {
    Cpu saved = *c;
    c->r[0] = slot_ctx_plus_12;
    c->r[1] = 0;
    c->r[14] = 0xFFFFFFF0u;
    g_sin_irq[c->id]++;
    cpu_llama(c, PTA_BACKUP_GET_BUF);
    g_sin_irq[c->id]--;
    uint32_t ret = c->r[0];
    *c = saved;
    return ret;
}

void pta_read_backup(Cpu *c) {
    if (!g_save_loaded) pta_save_init();
    uint32_t backup_ctx = rd32_9(PTA_BACKUP_CTX_REF);
    if (!backup_ctx || (backup_ctx & 0xFF000000u) != 0x02000000u) return;
    int loaded = 0;
    for (uint32_t i = 0; i < PTA_SLOT_COUNT; i++) {
        uint32_t buf = call_backup_get_buffer(c, backup_ctx + i * 120u + 12u);
        if ((buf & 0xFF000000u) == 0x02000000u) {
            uint32_t off = buf & 0x3FFFFFu;
            if (off + PTA_SLOT_LEN <= sizeof(g_main)) {
                memcpy(g_main + off, g_save_data + i * PTA_SLOT_STRIDE, PTA_SLOT_LEN);
                loaded++;
            }
        }
    }
    g_backup_ready = 1;
    fprintf(stderr, "[save] read %d backup slots into RAM (ctx=%08X)\n", loaded, backup_ctx);
}

void pta_write_backup(Cpu *c) {
    if (!g_backup_ready) return;  // ignore boot-time slot initialization before pta_read_backup()
    if (!g_save_loaded) pta_save_init();
    uint32_t backup_ctx = rd32_9(PTA_BACKUP_CTX_REF);
    if (!backup_ctx || (backup_ctx & 0xFF000000u) != 0x02000000u) return;
    int wrote = 0;
    for (uint32_t i = 0; i < PTA_SLOT_COUNT; i++) {
        uint32_t buf = call_backup_get_buffer(c, backup_ctx + i * 120u + 12u);
        if ((buf & 0xFF000000u) == 0x02000000u) {
            uint32_t off = buf & 0x3FFFFFu;
            if (off + PTA_SLOT_LEN <= sizeof(g_main)) {
                memcpy(g_save_data + i * PTA_SLOT_STRIDE, g_main + off, PTA_SLOT_LEN);
                wrote++;
            }
        }
    }
    if (wrote) {
        pta_save_flush();
        fprintf(stderr, "[save] wrote %d backup slots to %s (active=%u, ctx=%08X)\n",
                wrote, PTA_SAVE_FILE, (unsigned)rd8_9(backup_ctx + 480u), backup_ctx);
    }
}
