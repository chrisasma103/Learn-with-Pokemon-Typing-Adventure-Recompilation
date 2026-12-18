// Learn with Pokemon: Typing Adventure (Europe / UZPP) - Native Static Recompilation Entry Point.
#include "compat.h"
#include "ds.h"
#include "keyboard_pta.h"
#include "save_pta.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifndef _WIN32
#include <dirent.h>
#include <strings.h>
#endif

void apunta_fallo(const char *que);
extern volatile uint32_t g_actividad;

void nombre_cambia(void) {}
void nombre_por_frame(void) {
    pta_kbd_frame();
}

static void volcado(Cpu *c) {
    fprintf(stderr, "  %s in function %08X (%s)\n", c->id ? "ARM7" : "ARM9", c->func & ~1u,
            (c->func & 1) ? "Thumb" : "ARM");
    for (int i = 0; i < 16; i++)
        fprintf(stderr, "    r%-2d %08X%s", i, c->r[i], i % 4 == 3 ? "\n" : "");
    extern void ds_info(int id);
    ds_info(c->id);
    fprintf(stderr, "    CPSR %08X  stack:", cpu_get_cpsr(c));
    for (int i = 0; i < 16; i++)
        fprintf(stderr, " %08X", c->id ? rd32_7(c->r[13] + 4 * i) : rd32_9(c->r[13] + 4 * i));
    fprintf(stderr, "\n");
}

static DWORD WINAPI vigilante(LPVOID p) {
    (void)p;
    uint32_t antes = ~0u;
    const char *lim = getenv("PTA_LIMIT");
    if (!lim) lim = getenv("MKDS_LIMITE");
    int limite = lim ? atoi(lim) : 0, pasados = 0;
    for (;;) {
        Sleep(3000);
        pasados += 3;
        if (limite && pasados >= limite) {
            fprintf(stderr, "\n[pta] %d s limit reached; CPU state:\n", pasados);
            volcado(&g_cpu9);
            volcado(&g_cpu7);
            ExitProcess(0);
        }
        if (g_actividad == antes) {
            fprintf(stderr, "\n[pta] stalled 3 s without hardware activity\n");
            volcado(&g_cpu9);
            volcado(&g_cpu7);
            apunta_fallo("stalled 3 s without hardware activity");
            ExitProcess(7);
        }
        antes = g_actividad;
    }
}

void apunta_fallo(const char *que) {
    FILE *f = fopen("crash_log.txt", "a");
    if (!f) return;
    time_t t = time(NULL);
    struct tm *l = localtime(&t);
    char fecha[32] = "?";
    if (l) strftime(fecha, sizeof fecha, "%Y-%m-%d %H:%M:%S", l);
    fprintf(f, "%s  ARM9 @ %08X (fn %08X, lr %08X)  ARM7 @ %08X (fn %08X)\n[pta] %s\n\n", fecha,
            g_cpu9.r[15], g_cpu9.func, g_cpu9.r[14], g_cpu7.r[15], g_cpu7.func, que);
    fclose(f);
}

#ifdef _WIN32
static LONG WINAPI al_romperse(EXCEPTION_POINTERS *e) {
    DWORD cod = e->ExceptionRecord->ExceptionCode;
    if (cod != EXCEPTION_ACCESS_VIOLATION && cod != EXCEPTION_STACK_OVERFLOW &&
        cod != EXCEPTION_ILLEGAL_INSTRUCTION && cod != EXCEPTION_INT_DIVIDE_BY_ZERO)
        return EXCEPTION_CONTINUE_SEARCH;
    fprintf(stderr, "\n[pta] fatal host exception %08lX\n", cod);
    volcado(&g_cpu9);
    volcado(&g_cpu7);
    fflush(stderr);
    ExitProcess(9);
}
#else
#include <signal.h>
static void al_romperse(int sen) {
    fprintf(stderr, "\n[pta] fatal host signal %d\n", sen);
    volcado(&g_cpu9);
    volcado(&g_cpu7);
    fflush(stderr);
    _exit(9);
}
#endif

static void *carga(const char *ruta, size_t *n) {
    FILE *f = fopen(ruta, "rb");
    if (!f) { perror(ruta); exit(1); }
    fseek(f, 0, SEEK_END);
    *n = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    void *p = malloc(*n);
    if (!p || fread(p, 1, *n, f) != *n) { fprintf(stderr, "Failed reading %s\n", ruta); exit(1); }
    fclose(f);
    return p;
}

static void lee_ajustes(void) {
    FILE *f = fopen("settings.ini", "r");
    if (!f) return;
    char linea[256];
    while (fgets(linea, sizeof linea, f)) {
        linea[strcspn(linea, "\r\n")] = 0;
        char *igual = strchr(linea, '=');
        if (!igual || linea[0] == '#' || linea[0] == ';' || linea[0] == '[') continue;
        *igual = 0;
        char var[64];
        snprintf(var, sizeof var, "PTA_%s", linea);
        if (!getenv(var)) _putenv_s(var, igual + 1);
        snprintf(var, sizeof var, "MKDS_%s", linea);
        if (!getenv(var)) _putenv_s(var, igual + 1);
    }
    fclose(f);
}

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint8_t *blz(const uint8_t *buf, size_t len, size_t *sal) {
    uint32_t crece = le32(buf + len - 4);
    uint8_t *out = malloc(len + crece);
    memcpy(out, buf, len);
    *sal = len + crece;
    if (!crece) return out;
    uint32_t cab = le32(buf + len - 8);
    size_t cab_len = cab >> 24, cod_len = cab & 0xFFFFFF;
    size_t crudo = len - cod_len;
    size_t src = len - cab_len, dst = len + crece;
    while (dst > crudo && src > crudo) {
        uint8_t flags = buf[--src];
        for (int k = 0; k < 8 && dst > crudo && src > crudo; k++, flags <<= 1) {
            if (flags & 0x80) {
                uint8_t b1 = buf[src - 1], b2 = buf[src - 2];
                src -= 2;
                int largo = (b1 >> 4) + 3, desp = (((b1 & 15) << 8) | b2) + 3;
                for (int i = 0; i < largo && dst > 0; i++, dst--) out[dst - 1] = out[dst - 1 + desp];
            } else {
                out[--dst] = buf[--src];
            }
        }
    }
    return out;
}

static void carga_codigo(const uint8_t *rom, size_t n) {
    uint32_t a9o = le32(rom + 0x20), a9ram = le32(rom + 0x28), a9t = le32(rom + 0x2C);
    uint32_t a7o = le32(rom + 0x30), a7ram = le32(rom + 0x38), a7t = le32(rom + 0x3C);
    if ((size_t)a9o + a9t > n || (size_t)a7o + a7t > n) { fprintf(stderr, "Incomplete ROM\n"); exit(1); }
    const uint8_t *crudo = rom + a9o;
    uint8_t *arm9 = malloc(a9t);
    memcpy(arm9, crudo, a9t);
    size_t t9 = a9t;
    static const uint8_t magia[8] = {0x21, 0x06, 0xC0, 0xDE, 0xDE, 0xC0, 0x06, 0x21};
    for (uint32_t i = 0x1C; i + 8 <= a9t; i += 4) {
        if (memcmp(crudo + i, magia, 8)) continue;
        uint32_t mp = i - 0x1C, fin = le32(crudo + mp + 0x14);
        if (fin) {
            size_t corte = fin - a9ram, td;
            uint8_t *dec = blz(crudo, corte, &td);
            free(arm9);
            t9 = td + (a9t - corte);
            arm9 = malloc(t9);
            memcpy(arm9, dec, td);
            memcpy(arm9 + td, crudo + corte, a9t - corte);
            free(dec);
            memset(arm9 + mp + 0x14, 0, 4);
        }
        break;
    }
    memcpy(g_main + (a9ram & 0x3FFFFF), arm9, t9);
    memcpy(g_main + (a7ram & 0x3FFFFF), rom + a7o, a7t);
    free(arm9);
}

#ifndef _WIN32
static void ve_a_la_carpeta_del_juego(void) {
    static char ruta[MAX_PATH];
#ifdef __APPLE__
    uint32_t tam = sizeof ruta;
    if (_NSGetExecutablePath(ruta, &tam)) return;
#else
    ssize_t n = readlink("/proc/self/exe", ruta, sizeof ruta - 1);
    if (n <= 0) return;
    ruta[n] = 0;
#endif
    char *barra = strrchr(ruta, '/');
    if (!barra) return;
    *barra = 0;
    barra = strrchr(ruta, '/');
    if (barra && !strcmp(barra + 1, "build")) *barra = 0;
    if (chdir(ruta)) {}
}
#else
static void ve_a_la_carpeta_del_juego(void) {
    wchar_t ruta[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, ruta, MAX_PATH);
    if (!n || n >= MAX_PATH) return;
    wchar_t *barra = wcsrchr(ruta, L'\\');
    if (!barra) return;
    *barra = 0;
    barra = wcsrchr(ruta, L'\\');
    if (barra && !_wcsicmp(barra + 1, L"build")) *barra = 0;
    SetCurrentDirectoryW(ruta);
}
#endif

static int is_uzpp_rom(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    uint8_t hdr[16];
    int ok = (fread(hdr, 1, sizeof hdr, f) == sizeof hdr) && memcmp(hdr + 12, "UZPP", 4) == 0;
    fclose(f);
    return ok;
}

static const char *find_rom(void) {
    const char *env = getenv("PTA_ROM");
    if (env && *env) return env;
    static const char *candidates[] = {
        "Learn with Pokemon - Typing Adventure (Europe).nds",
        "rom/pta.nds",
        "pta.nds",
    };
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++) {
        FILE *f = fopen(candidates[i], "rb");
        if (f) { fclose(f); return candidates[i]; }
    }
    // Auto-detect any Europe (UZPP) .nds ROM in the game directory regardless of filename
    static char found[MAX_PATH];
#ifdef _WIN32
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA("*.nds", &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && is_uzpp_rom(fd.cFileName)) {
                snprintf(found, sizeof found, "%s", fd.cFileName);
                FindClose(h);
                return found;
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
#else
    DIR *d = opendir(".");
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            size_t len = strlen(de->d_name);
            if (len > 4 && strcasecmp(de->d_name + len - 4, ".nds") == 0 && is_uzpp_rom(de->d_name)) {
                snprintf(found, sizeof found, "%s", de->d_name);
                closedir(d);
                return found;
            }
        }
        closedir(d);
    }
#endif
    return NULL;
}

static int arranca(void) {
    ve_a_la_carpeta_del_juego();
    lee_ajustes();
    // Default console language to English (1) for UK/Europe UZPP ROM
    if (!getenv("MKDS_IDIOMA")) _putenv_s("MKDS_IDIOMA", "1");
    if (getenv("PTA_HEADLESS") && !getenv("MKDS_OCULTO")) _putenv_s("MKDS_OCULTO", "1");
    if (getenv("PTA_CAPTURE") && !getenv("MKDS_CAPTURA")) _putenv_s("MKDS_CAPTURA", getenv("PTA_CAPTURE"));
    if (getenv("PTA_CAPTURE_EVERY") && !getenv("MKDS_CAPTURA_CADA")) _putenv_s("MKDS_CAPTURA_CADA", getenv("PTA_CAPTURE_EVERY"));
    if (getenv("PTA_SCRIPT") && !getenv("MKDS_GUION")) _putenv_s("MKDS_GUION", getenv("PTA_SCRIPT"));

    const char *rom_path = find_rom();
    if (!rom_path) {
        fprintf(stderr, "ROM not found. Place 'Learn with Pokemon - Typing Adventure (Europe).nds' next to the executable.\n");
        return 1;
    }
    size_t n;
    uint8_t *rom = carga(rom_path, &n);
    carga_codigo(rom, n);
    memcpy(g_main + 0x3FFE00, rom, 0x170);
    ds_pon_rom(rom, n);

    // NitroSDK OS configuration for Learn with Pokemon: Typing Adventure (Europe / UZPP)
    g_so[0] = (SoConfig){
        .cp_save = 0x020941C4,
        .cp_restore = 0x02094204,
        .reschedule = 0x020997C9,  // Thumb!
        .cola_irq = 0x027E23D4,
        .flag_resched = 0x020F2DE8,
        .off_estado = 0x64,
        .off_enlace = 0x78,
        .off_sig = 0x80,
    };
    g_so[1] = (SoConfig){
        .cp_save = 0,
        .cp_restore = 0,
        .reschedule = 0x037FC430,  // ARM
        .cola_irq = 0x03805408,
        .flag_resched = 0x038054A0,
        .off_estado = 0x48,
        .off_enlace = 0x5C,
        .off_sig = 0x64,
    };

    pta_save_init();
    CreateThread(NULL, 0, vigilante, NULL, 0, NULL);
#ifdef _WIN32
    AddVectoredExceptionHandler(1, al_romperse);
#else
    signal(SIGSEGV, al_romperse);
    signal(SIGILL, al_romperse);
    signal(SIGFPE, al_romperse);
    signal(SIGBUS, al_romperse);
#endif
    ds_arranca(0x02000800, 0x02380000);
    return 0;
}

#ifdef _WIN32
#include <mmsystem.h>
int main(void) {
    timeBeginPeriod(1);
    return arranca();
}
#else
#ifdef __linux__
#include <sys/prctl.h>
#endif
__thread CompatFibra *compat_fibra_actual;
static void *hilo_juego(void *p) {
    (void)p;
#ifdef __linux__
    prctl(PR_SET_TIMERSLACK, 1, 0, 0, 0);  // prevent laptop power-save timer batching from stalling ARM7 audio timers
#endif
    exit(arranca());
}
void ventana_usa_hilo_principal(int si);
void ventana_hilo_principal(void);
int main(void) {
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 256u << 20);
    pthread_t h;
#ifdef __APPLE__
    int principal = 1;
#else
    int principal = getenv("PTA_MAIN_THREAD") && atoi(getenv("PTA_MAIN_THREAD"));
#endif
    ventana_usa_hilo_principal(principal);
    if (pthread_create(&h, &a, hilo_juego, NULL)) {
        ventana_usa_hilo_principal(0);
        return arranca();
    }
    if (principal) ventana_hilo_principal();
    pthread_join(h, NULL);
    return 0;
}
#endif
