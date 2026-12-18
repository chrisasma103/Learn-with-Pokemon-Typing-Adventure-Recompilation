// Synchronous Nintendo DS SPU Mixer (32,728.5 Hz native cycle-exact) + Lock-Free Stereo Ring Buffer.
//
// Just like cycle-accurate DS emulators (melonDS / DeSmuME), all 16 SPU channels are mixed
// synchronously on the emulation timeline (every 1,024 DS cycles = exact hardware SPU sample clock)
// BEFORE any ARM7 sound register write or NNS_SndStrm double-buffer refill.
// This eliminates MMIO register races and NNS_SndStrm half-buffer tearing completely.
//
// The host audio callback (SDL2 on Linux / waveOut on Windows, at 48 kHz) simply drains the
// lock-free ring buffer with linear interpolation and gentle dynamic rate control.
#include "compat.h"  // before cpu.h (R macro collides with windows.h)
#ifdef _WIN32
#include <mmsystem.h>
#else
#include <SDL2/SDL.h>
#endif
#include "ds.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#define FREC 48000
#define MUESTRAS 512   // per host audio callback (~10.7 ms at 48 kHz -> small OS bursts)
#define NBUF 6
#define SPU_CICLOS 1024u  // exact NDS hardware SPU clock: 33,513,982 / 1024 = 32,728.498 Hz
#define SPU_FREC (33513982.0 / 1024.0)

// Lock-free SPSC stereo ring buffer (16,384 frames = ~500 ms at 32.7 kHz)
#define RING_SZ 16384u
#define RING_MASK (RING_SZ - 1u)
#define RING_TARGET 2560  // ~78 ms buffered target: absorbs PipeWire/OS multi-callback bursts with zero underruns

extern uint8_t *ds_io7(void);
uint32_t g_snd_gen[16];  // incremented by io7_wr when channel bit 31 transitions 0 -> 1

typedef struct {
    uint32_t gen;
    int activo;
    double pos;
    int16_t adpcm, adpcm_prev, adpcm_bucle;
    int idx, idx_bucle, bucle_guardado;
    uint32_t ultimo;
    uint16_t lfsr;
} Canal;

static Canal canal[16];
static volatile int volumen = 100, silencio;  // F1 menu (0-100)
static volatile int voz_modo = 0;             // 0 = Full, 1 = Names & Letters Only, 2 = Off

static int16_t ring_buf[RING_SZ * 2];
static volatile uint32_t ring_wr, ring_rd;
static uint64_t spu_ciclo;
static int spu_en_marcha;

void sonido_pon_volumen(int v, int s) {
    volumen = v < 0 ? 0 : v > 100 ? 100 : v;
    silencio = s;
}
int pta_voz_modo(void) { return voz_modo; }
void pta_pon_voz_modo(int m) { voz_modo = (m >= 0 && m <= 2) ? m : 0; }

// Called from T_0201E8F0 (MixSound::Play) after resolving the 6-byte SoundData.bin row index.
// Category 6 = voice acting streams:
//   - 438..521: individual digits, letters, and key names (gv_0_0..9, gv_1_a..z, gv_2_*)
//   - 525..960 and 1098..1099: Pokemon names (pgv_*)
//   - all other category 6 streams: announcer commentary, counts, title narration, etc.
int pta_voice_should_skip(uint32_t accessor, uint32_t row_idx) {
    int mode = voz_modo;
    if (mode == 0) return 0;
    if ((accessor & 0xFF000000u) != 0x02000000u) return 0;
    uint32_t tbl_obj = rd32_9(accessor + 4u);
    if ((tbl_obj & 0xFF000000u) != 0x02000000u) return 0;
    uint32_t tbl_base = rd32_9(tbl_obj + 16u);
    if ((tbl_base & 0xFF000000u) != 0x02000000u) return 0;
    uint32_t row = tbl_base + row_idx * 6u;
    uint8_t cat = rd8_9(row + 4u);
    if (cat != 6u) return 0;  // keep all BGM, ME, Pokemon cries (pv_*), and SE
    if (mode == 2) return 1;  // No Voice Acting
    uint16_t strm_id = rd16_9(row);
    int is_letter_or_key = (strm_id >= 438u && strm_id <= 521u);
    int is_pokemon_name = (strm_id >= 525u && strm_id <= 960u) || strm_id == 1098u || strm_id == 1099u;
    return !(is_letter_or_key || is_pokemon_name);
}

void repe_audio(const int16_t *m, int n);  // repeticion.c

static const int adpcm_idx[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
static const uint16_t adpcm_paso[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66,
    73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449,
    494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272,
    2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493,
    10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};

static inline uint32_t r32(const uint8_t *io, uint32_t o) { uint32_t v; memcpy(&v, io + o, 4); return v; }
static inline uint16_t r16(const uint8_t *io, uint32_t o) { uint16_t v; memcpy(&v, io + o, 2); return v; }

static void adpcm_paso1(Canal *c, uint8_t n) {
    c->adpcm_prev = c->adpcm;
    int paso = adpcm_paso[c->idx];
    int dif = paso / 8;
    if (n & 1) dif += paso / 4;
    if (n & 2) dif += paso / 2;
    if (n & 4) dif += paso;
    int s = c->adpcm + ((n & 8) ? -dif : dif);
    if (s > 0x7FFF) s = 0x7FFF;
    if (s < -0x7FFF) s = -0x7FFF;
    c->adpcm = (int16_t)s;
    c->idx += adpcm_idx[n & 7];
    if (c->idx < 0) c->idx = 0;
    if (c->idx > 88) c->idx = 88;
}

static void reinicia(Canal *c, uint32_t sad) {
    c->activo = 1;
    c->pos = 0;
    c->bucle_guardado = 0;
    c->ultimo = 0;
    c->lfsr = 0x7FFF;
    uint32_t h = rd32_7(sad);
    c->adpcm = (int16_t)(h & 0xFFFF);
    c->adpcm_prev = c->adpcm;
    c->idx = (int)((h >> 16) & 0x7F);
    if (c->idx > 88) c->idx = 88;
}

typedef struct {
    uint32_t sad, total, bucle, cnt;
    double paso;
    int formato, rep, vol, desp, pan, en_ram;
} ChPrep;

static inline uint8_t spu_rd8(uint32_t a, int en_ram) {
    return en_ram ? g_main[a & 0x3FFFFFu] : (uint8_t)rd8_7(a);
}

static inline int16_t spu_rd16(uint32_t a, int en_ram) {
    if (en_ram) {
        int16_t v;
        memcpy(&v, g_main + (a & 0x3FFFFEu), 2);
        return v;
    }
    return (int16_t)rd16_7(a);
}

static inline int16_t muestra_fast(int n, const ChPrep *p_ch) {
    Canal *c = &canal[n];
    uint32_t sad = p_ch->sad, total = p_ch->total, bucle = p_ch->bucle;
    int formato = p_ch->formato, rep = p_ch->rep, en_ram = p_ch->en_ram;
    double paso = p_ch->paso;
    uint32_t p = (uint32_t)c->pos;
    if (p >= total) {
        if (rep == 2 || total == 0) {
            c->activo = 0;
            uint8_t *w = ds_io7();
            w[0x400 + 16 * n + 3] &= 0x7F;
            return 0;
        }
        c->pos = bucle + (c->pos - total);
        p = (uint32_t)c->pos;
        if (formato == 2 && c->bucle_guardado) {
            c->adpcm = c->adpcm_bucle; c->adpcm_prev = c->adpcm_bucle; c->idx = c->idx_bucle; c->ultimo = bucle;
        }
    }
    double frac = c->pos - (double)p;
    int16_t s = 0;
    switch (formato) {
    case 0: {
        int32_t s0 = (int8_t)spu_rd8(sad + p, en_ram) << 8;
        uint32_t p1 = (p + 1 < total) ? p + 1 : (rep == 1 ? bucle : p);
        int32_t s1 = (int8_t)spu_rd8(sad + p1, en_ram) << 8;
        s = (int16_t)(s0 + (int32_t)((s1 - s0) * frac));
        break;
    }
    case 1: {
        int32_t s0 = spu_rd16(sad + p * 2, en_ram);
        uint32_t p1 = (p + 1 < total) ? p + 1 : (rep == 1 ? bucle : p);
        int32_t s1 = spu_rd16(sad + p1 * 2, en_ram);
        s = (int16_t)(s0 + (int32_t)((s1 - s0) * frac));
        break;
    }
    case 2: {
        uint32_t target = (p + 1 < total) ? p + 1 : p;
        while (c->ultimo <= target) {
            if (c->ultimo == bucle && !c->bucle_guardado) {
                c->adpcm_bucle = c->adpcm; c->idx_bucle = c->idx; c->bucle_guardado = 1;
            }
            uint8_t b = spu_rd8(sad + 4 + (c->ultimo >> 1), en_ram);
            adpcm_paso1(c, (c->ultimo & 1) ? b >> 4 : b & 15);
            c->ultimo++;
        }
        if (p + 1 < total) {
            s = (int16_t)(c->adpcm_prev + (int32_t)((c->adpcm - c->adpcm_prev) * frac));
        } else {
            s = c->adpcm;
        }
        break;
    }
    default:
        if (n >= 8 && n <= 13) {
            int ciclo = (p_ch->cnt >> 24) & 7;
            s = ((p & 7) <= (uint32_t)ciclo) ? 0x7FFF : -0x7FFF;
        } else if (n >= 14) {
            uint32_t antes = (uint32_t)(c->pos - paso);
            for (uint32_t k = antes; k < p; k++) {
                int bit = c->lfsr & 1;
                c->lfsr >>= 1;
                if (bit) c->lfsr ^= 0x6000;
            }
            s = (c->lfsr & 1) ? -0x7FFF : 0x7FFF;
        }
        break;
    }
    c->pos += paso;
    return s;
}

// Called synchronously on the emulation thread (from actualiza() and before any ARM7 sound MMIO).
void sonido_avanza(uint64_t t) {
    if (!spu_en_marcha) {
        spu_ciclo = t;
        return;
    }
    if (t <= spu_ciclo) return;
    uint64_t dt = t - spu_ciclo;
    uint32_t n_muestras = (uint32_t)(dt / SPU_CICLOS);
    if (n_muestras == 0) return;
    if (n_muestras > 2048) {
        // Large wall-clock jump (e.g. system suspend): cap catch-up to avoid stalling
        spu_ciclo = t;
        n_muestras = 2048;
    } else {
        spu_ciclo += (uint64_t)n_muestras * SPU_CICLOS;
    }

    const uint8_t *io = ds_io7();
    uint16_t soundcnt = r16(io, 0x500);
    int maestro = soundcnt & 0x7F;
    static const int desp_tab[4] = {0, 1, 2, 4};
    ChPrep prep[16];
    int activos = 0;
    if (soundcnt & 0x8000) {
        for (int n = 0; n < 16; n++) {
            uint32_t o = 0x400 + 16 * n;
            uint32_t cnt = r32(io, o);
            Canal *c = &canal[n];
            if (c->gen != g_snd_gen[n]) {
                c->gen = g_snd_gen[n];
                reinicia(c, r32(io, o + 4) & 0x07FFFFFC);
            }
            if ((cnt & 0x80000000) && c->activo) {
                ChPrep *p = &prep[n];
                uint16_t tmr = r16(io, o + 8);
                uint32_t pnt = r16(io, o + 0xA), len = r32(io, o + 0xC) & 0x3FFFFF;
                p->cnt = cnt;
                p->sad = r32(io, o + 4) & 0x07FFFFFC;
                p->en_ram = ((p->sad & 0x0F000000u) == 0x02000000u);
                p->formato = (cnt >> 29) & 3;
                p->rep = (cnt >> 27) & 3;
                switch (p->formato) {
                case 0: p->total = (pnt + len) * 4; p->bucle = pnt * 4; break;
                case 1: p->total = (pnt + len) * 2; p->bucle = pnt * 2; break;
                case 2: p->total = (pnt + len) * 8; p->bucle = pnt * 8; if (p->total >= 8) p->total -= 8; p->bucle = p->bucle >= 8 ? p->bucle - 8 : 0; break;
                default: p->total = 0xFFFFFFFF; p->bucle = 0; break;
                }
                p->paso = 512.0 / (double)(0x10000 - tmr);
                p->vol = cnt & 0x7F;
                p->desp = desp_tab[(cnt >> 8) & 3];
                p->pan = (cnt >> 16) & 0x7F;
                activos |= (1 << n);
            }
        }
    }

    uint32_t wr = ring_wr;
    uint32_t rd = __atomic_load_n(&ring_rd, __ATOMIC_ACQUIRE);
    int vol_global = silencio ? 0 : volumen;
    int escala_global = maestro * vol_global;

    for (uint32_t i = 0; i < n_muestras; i++) {
        int32_t izq = 0, der = 0;
        if (activos) {
            int mask = activos;
            while (mask) {
                int n = __builtin_ctz(mask);
                mask &= mask - 1;
                if (!canal[n].activo) { activos &= ~(1 << n); continue; }
                const ChPrep *p = &prep[n];
                int32_t s = muestra_fast(n, p);
                s = ((s * p->vol) >> 7) >> p->desp;
                izq += (s * (128 - p->pan)) >> 7;
                der += (s * p->pan) >> 7;
            }
            izq = (izq * escala_global) / 51200;
            der = (der * escala_global) / 51200;
            if (izq > 32767) izq = 32767;
            if (izq < -32768) izq = -32768;
            if (der > 32767) der = 32767;
            if (der < -32768) der = -32768;
        }
        if ((uint32_t)(wr - rd) < RING_SZ - 1u) {
            uint32_t idx = (wr & RING_MASK) * 2u;
            ring_buf[idx] = (int16_t)izq;
            ring_buf[idx + 1u] = (int16_t)der;
            wr++;
        }
    }
    __atomic_store_n(&ring_wr, wr, __ATOMIC_RELEASE);
}

// Host audio thread: resamples 32,728.5 Hz DS ring buffer -> 48,000 Hz stereo with dynamic rate control.
static double host_frac;
static int16_t last_l, last_r;

static void mezcla_host(int16_t *sal, int n_muestras) {
    uint32_t wr = __atomic_load_n(&ring_wr, __ATOMIC_ACQUIRE);
    uint32_t rd = ring_rd;
    uint32_t avail = wr - rd;

    // If ring buffer grew too full (e.g. window drag), trim smoothly to keep latency low
    if (avail > 8192u) {
        rd = wr - (uint32_t)RING_TARGET;
        avail = (uint32_t)RING_TARGET;
        host_frac = 0.0;
    }

    // Gentle dynamic rate control keeps buffer fill centered around RING_TARGET (~78 ms)
    double base_step = SPU_FREC / (double)FREC;
    double err = (double)((int32_t)avail - RING_TARGET);
    double adj = err * 0.000010;
    if (adj < -0.005) adj = -0.005;
    if (adj > 0.005) adj = 0.005;
    double step = base_step * (1.0 + adj);

    for (int i = 0; i < n_muestras; i++) {
        if (avail >= 2u) {
            uint32_t i0 = (rd & RING_MASK) * 2u;
            uint32_t i1 = ((rd + 1u) & RING_MASK) * 2u;
            int32_t l0 = ring_buf[i0], r0 = ring_buf[i0 + 1u];
            int32_t l1 = ring_buf[i1], r1 = ring_buf[i1 + 1u];
            last_l = (int16_t)(l0 + (int32_t)((l1 - l0) * host_frac));
            last_r = (int16_t)(r0 + (int32_t)((r1 - r0) * host_frac));
            sal[i * 2] = last_l;
            sal[i * 2 + 1] = last_r;
            host_frac += step;
            uint32_t adv = (uint32_t)host_frac;
            if (adv > 0u) {
                if (adv >= avail) adv = avail - 1u;
                rd += adv;
                avail -= adv;
                host_frac -= (double)adv;
            }
        } else {
            // Smooth decay to zero on startup/underrun to avoid any audible click
            last_l = (int16_t)((int32_t)last_l * 31 / 32);
            last_r = (int16_t)((int32_t)last_r * 31 / 32);
            sal[i * 2] = last_l;
            sal[i * 2 + 1] = last_r;
        }
    }
    __atomic_store_n(&ring_rd, rd, __ATOMIC_RELEASE);
}

#ifdef _WIN32
static DWORD WINAPI hilo_sonido(LPVOID p) {
    (void)p;
    HANDLE evento = CreateEventW(NULL, FALSE, FALSE, NULL);
    WAVEFORMATEX wf = {WAVE_FORMAT_PCM, 2, FREC, FREC * 4, 4, 16, 0};
    HWAVEOUT wo;
    if (waveOutOpen(&wo, WAVE_MAPPER, &wf, (DWORD_PTR)evento, 0, CALLBACK_EVENT) != MMSYSERR_NOERROR) {
        fprintf(stderr, "[audio] failed to open audio output\n");
        return 0;
    }
    static int16_t datos[NBUF][MUESTRAS * 2];
    static WAVEHDR cab[NBUF];
    for (int b = 0; b < NBUF; b++) {
        cab[b].lpData = (LPSTR)datos[b];
        cab[b].dwBufferLength = sizeof datos[b];
        waveOutPrepareHeader(wo, &cab[b], sizeof cab[b]);
        mezcla_host(datos[b], MUESTRAS);
        repe_audio(datos[b], MUESTRAS);
        waveOutWrite(wo, &cab[b], sizeof cab[b]);
    }
    for (;;) {
        WaitForSingleObject(evento, 100);
        for (int b = 0; b < NBUF; b++) {
            if (!(cab[b].dwFlags & WHDR_DONE)) continue;
            mezcla_host(datos[b], MUESTRAS);
            repe_audio(datos[b], MUESTRAS);
            waveOutWrite(wo, &cab[b], sizeof cab[b]);
        }
    }
}

void sonido_inicia(void) {
    if (getenv("MKDS_OCULTO") || getenv("MKDS_SIN_SONIDO")) return;
    spu_en_marcha = 1;
    HANDLE h = CreateThread(NULL, 0, hilo_sonido, NULL, 0, NULL);
    SetThreadPriority(h, THREAD_PRIORITY_ABOVE_NORMAL);
}
#else
static void SDLCALL pide_sonido(void *u, Uint8 *datos, int bytes) {
    (void)u;
    int n = bytes / 4;
    mezcla_host((int16_t *)datos, n);
    repe_audio((int16_t *)datos, n);
}

void sonido_inicia(void) {
    if (getenv("MKDS_OCULTO") || getenv("MKDS_SIN_SONIDO")) return;
    if (SDL_InitSubSystem(SDL_INIT_AUDIO)) { fprintf(stderr, "[audio] SDL: %s\n", SDL_GetError()); return; }
    SDL_AudioSpec quiero = {0}, tengo;
    quiero.freq = FREC;
    quiero.format = AUDIO_S16SYS;
    quiero.channels = 2;
    quiero.samples = MUESTRAS;
    quiero.callback = pide_sonido;
    SDL_AudioDeviceID d = SDL_OpenAudioDevice(NULL, 0, &quiero, &tengo, 0);
    if (!d) { fprintf(stderr, "[audio] failed to open audio output: %s\n", SDL_GetError()); return; }
    spu_en_marcha = 1;
    SDL_PauseAudioDevice(d, 0);
}
#endif

int sonido_activo(void) { return !getenv("MKDS_OCULTO") && !getenv("MKDS_SIN_SONIDO"); }
