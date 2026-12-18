// Ventana para Linux (y cualquier sistema con SDL2): lo mismo que ventana.c (la de Windows) con SDL2 y OpenGL.
// Las dos pantallas de la DS una encima de otra (x2), el teclado como botones, el ratón como lápiz en la de
// abajo y los mandos con la API GameController de SDL (Xbox, PlayStation y los que SDL conozca).
//
// Controles:  flechas = cruceta   X = A   Z = B   S = X   A = Y
//             Q = L   W = R   Enter = Start   Retroceso = Select   F11 = pantalla completa
//             F10 = guardar los últimos 30 segundos en vídeo (repeticiones/)   F1 = menú de ajustes
// Mando: botón de abajo = A, derecha = B, arriba = X, izquierda = Y (por posición, como la DS), LB/LT = L,
//        RB/RT = R, Start, Back/Create = Select, cruceta o stick izquierdo; L3 + R3 = menú de ajustes
//        Los botones (no la cruceta) se pueden cambiar en el menú, F1 > Mandos (mando_botones, menu.cpp)
//
// Como en Windows, las imágenes se pintan en un hilo aparte (hilo_pinta) al ritmo del monitor, desde una cola de
// NM imágenes con la hora a la que toca enseñar cada una (así caben las intermedias de MKDS_FPS).
// El cartel de la repetición instantánea va en el título de la ventana (aquí no hay GDI para dibujar texto).
#include "compat.h"
#include <SDL2/SDL.h>
#include <pthread.h>
#include <time.h>
#include <SDL2/SDL_opengl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "video.h"
#include "gpu3d.h"
#include "menu.h"
#include "keyboard_pta.h"

#define ESCALA 2

const char *repe_aviso(void);
void repe_frame(const uint32_t *arriba, const uint32_t *abajo);
void repe_guarda(void);
int video_escala(void);
const uint32_t *video_hd(int abajo);

volatile uint16_t g_keyinput = 0x3FF;
volatile uint16_t g_keyxy = 0x3;
volatile int g_lapiz, g_lapiz_x, g_lapiz_y;
// Botones que pulsa el guion de pruebas (MKDS_GUION, en ds.c): se suman al teclado y al mando
volatile uint16_t g_guion_in = 0x3FF, g_guion_xy = 3;

typedef struct { uint32_t baja[256 * 384]; uint32_t hd[1024 * 1536]; } Marco;
#define NM 8
static Marco marcos[NM];
static int64_t marco_ts[NM];   // cuándo enseñarla; 0 = aún no está lista
static int i_escribe, i_reservada;
static volatile int i_viendo = -1;
static volatile LONG enseñadas;
static const Marco *ultimo = &marcos[0];
static CRITICAL_SECTION cs_marcos, cs_destino;

static SDL_Window *ventana;
static SDL_GLContext contexto;

// macOS solo deja abrir ventanas y leer eventos en el hilo principal, y el juego va en otro (main_mkds.c, por la pila
// de 256 MB). Ahí el hilo principal se queda en ventana_hilo_principal y hace lo que le pide el juego (en_principal).
// En Linux también se puede probar con MKDS_HILO_PRINCIPAL=1.
static pthread_mutex_t pp_m = PTHREAD_MUTEX_INITIALIZER, pp_llamada = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t pp_pide = PTHREAD_COND_INITIALIZER, pp_hecho = PTHREAD_COND_INITIALIZER;
static void (*volatile pp_pendiente)(void);
static volatile int pp_usa, pp_video;

void ventana_usa_hilo_principal(int si) { pp_usa = si; }

static void en_principal(void (*f)(void)) {
    if (!pp_usa) { f(); return; }
    pthread_mutex_lock(&pp_llamada);  // de uno en uno
    pthread_mutex_lock(&pp_m);
    pp_pendiente = f;
    pthread_cond_signal(&pp_pide);
    while (pp_pendiente) pthread_cond_wait(&pp_hecho, &pp_m);
    pthread_mutex_unlock(&pp_m);
    pthread_mutex_unlock(&pp_llamada);
}

// No vuelve (el juego termina con exit). Mientras no hay nada que hacer, recoge los eventos del sistema cada pocos ms:
// SDL a veces pide cosas al hilo principal desde otros hilos (al poner el contexto de OpenGL) y si no, esperarían.
void ventana_hilo_principal(void) {
    pthread_mutex_lock(&pp_m);
    for (;;) {
        if (!pp_pendiente) {
            struct timespec t;
            clock_gettime(CLOCK_REALTIME, &t);
            t.tv_nsec += 4000000;
            if (t.tv_nsec >= 1000000000) { t.tv_sec++; t.tv_nsec -= 1000000000; }
            pthread_cond_timedwait(&pp_pide, &pp_m, &t);
        }
        void (*f)(void) = pp_pendiente;
        pthread_mutex_unlock(&pp_m);
        if (f) f();
        else if (pp_video) SDL_PumpEvents();
        pthread_mutex_lock(&pp_m);
        if (f) {
            pp_pendiente = NULL;
            pthread_cond_broadcast(&pp_hecho);
        }
    }
}
static int oculto, pantalla_completa;
static int dst_x, dst_y, dst_w = 256 * ESCALA, dst_h = 384 * ESCALA;  // dónde va la imagen (en puntos de la ventana)
static uint16_t teclado_in = 0x3FF, teclado_xy = 3;
static char titulo[160];
static volatile int titulo_nuevo;

static int64_t reloj(void) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}
int64_t ventana_reloj(void) { return reloj(); }

// Disposición de las pantallas (DISPOSICION en ajustes.ini, menú F1): 0 las dos iguales (una sobre otra en ventana,
// lado a lado en pantalla completa); 1 la de arriba con todo el alto y la táctil al lado, a un tercio de su tamaño y
// abajo a la derecha: juntas son 16:9; 2 la de arriba entera y la táctil pequeña superpuesta en esa esquina (issue
// #11). La táctil va en ov_*
static int disposicion = 1;
static int escala_entera;
static int ov_x, ov_y, ov_w, ov_h;
static volatile int pide_disp = -1;  // el menú la cambia: se hace en ventana_mensajes
static volatile int pide_entera = -1;
int ventana_disposicion(void) { return disposicion; }
void ventana_pon_disposicion(int d) { pide_disp = d >= 0 && d <= 2 ? d : 0; }
int ventana_escala_entera(void) { return escala_entera; }
void ventana_pon_escala_entera(int si) { pide_entera = si ? 1 : 0; }

static void calcula_destino(void) {
    int w, h;
    SDL_GetWindowSize(ventana, &w, &h);
    if (w <= 0 || h <= 0) return;
    EnterCriticalSection(&cs_destino);
    if (escala_entera) {
        if (disposicion == 1) {
            // Side-by-side (big top + smaller bottom): both screens at exact integer multiples of 256x192
            int k_top = h / 192;
            while (k_top > 1 && (k_top + 1) * 256 > w) k_top--;
            if (k_top < 1) k_top = 1;
            int k_bot = (w - k_top * 256) / 256;
            if (k_bot > h / 192) k_bot = h / 192;
            if (k_bot > k_top) k_bot = k_top;
            if (k_bot < 1) k_bot = 1;
            int top_w = k_top * 256, top_h = k_top * 192;
            ov_w = k_bot * 256;
            ov_h = k_bot * 192;
            dst_w = top_w + ov_w;
            dst_h = top_h;
            dst_x = (w - dst_w) / 2;
            dst_y = (h - dst_h) / 2;
            ov_x = dst_x + top_w;
            ov_y = dst_y + dst_h - ov_h;
        } else if (disposicion == 2) {
            int k_top = w / 256;
            if (h / 192 < k_top) k_top = h / 192;
            if (k_top < 1) k_top = 1;
            dst_w = k_top * 256;
            dst_h = k_top * 192;
            dst_x = (w - dst_w) / 2;
            dst_y = (h - dst_h) / 2;
            int k_bot = k_top / 3;
            if (k_bot < 1) k_bot = 1;
            int m = dst_w / 80;
            ov_w = k_bot * 256;
            ov_h = k_bot * 192;
            ov_x = dst_x + dst_w - ov_w - m;
            ov_y = dst_y + dst_h - ov_h - m;
        } else {
            int iw = pantalla_completa ? 512 : 256, ih = pantalla_completa ? 192 : 384;
            int k = w / iw;
            if (h / ih < k) k = h / ih;
            if (k < 1) k = 1;
            dst_w = iw * k;
            dst_h = ih * k;
            dst_x = (w - dst_w) / 2;
            dst_y = (h - dst_h) / 2;
            ov_x = dst_x + dst_w / 2;
            ov_w = dst_w / 2;
            ov_h = dst_h;
            ov_y = dst_y;
        }
        LeaveCriticalSection(&cs_destino);
        return;
    }
    int iw = pantalla_completa ? 512 : 256, ih = pantalla_completa ? 192 : 384;
    if (disposicion == 1) iw = 1024, ih = 576;  // 256x192 y 85x64 al lado: 16:9
    if (disposicion == 2) iw = 256, ih = 192;
    if (w * ih > h * iw) { dst_h = h; dst_w = h * iw / ih; }   // sobra ancho: bandas a los lados
    else { dst_w = w; dst_h = w * ih / iw; }                   // sobra alto: bandas arriba y abajo
    dst_x = (w - dst_w) / 2;
    dst_y = (h - dst_h) / 2;
    if (disposicion == 2) {  // superpuesta: un tercio del ancho, con un pequeño margen
        int m = dst_w / 80;
        ov_w = dst_w / 3;
        ov_h = ov_w * 3 / 4;
        ov_x = dst_x + dst_w - ov_w - m;
        ov_y = dst_y + dst_h - ov_h - m;
    } else {  // al lado: la de arriba, a todo el alto; la táctil, en lo que queda a la derecha y abajo
        ov_x = dst_x + dst_h * 4 / 3;
        ov_w = dst_x + dst_w - ov_x;
        ov_h = ov_w * 3 / 4;
        ov_y = dst_y + dst_h - ov_h;
    }
    LeaveCriticalSection(&cs_destino);
}

// La siguiente imagen pendiente cuya hora ya ha llegado (y se la queda el pintor); -1 si no hay ninguna. En cola: "la
// más nueva" tiraba una imagen cada vez que un pequeño temblor juntaba dos en un refresco (con 240 FPS en un monitor
// de 240 Hz salían 212-231). Solo se salta si hay 3 o más esperando, para no ir acumulando retraso.
static int elige_marco(void) {
    static int64_t visto;
    int64_t ya = reloj();
    EnterCriticalSection(&cs_marcos);
    int mejor = -1, primero = -1, pendientes = 0;
    for (int i = 0; i < NM; i++) {
        if (!marco_ts[i] || marco_ts[i] > ya) continue;
        if (mejor < 0 || marco_ts[i] > marco_ts[mejor]) mejor = i;
        if (marco_ts[i] <= visto) continue;
        pendientes++;
        if (primero < 0 || marco_ts[i] < marco_ts[primero]) primero = i;
    }
    int elegido = pendientes >= 3 || primero < 0 ? mejor : primero;
    if (elegido >= 0) { i_viendo = elegido; visto = marco_ts[elegido]; }
    LeaveCriticalSection(&cs_marcos);
    return elegido;
}

static GLuint tex_juego;
static int tex_w, tex_h;

static void gl_rect(float x, float y, float w, float h, float u0, float v0, float u1, float v1) {
    glBegin(GL_QUADS);
    glTexCoord2f(u0, v0); glVertex2f(x, y);
    glTexCoord2f(u1, v0); glVertex2f(x + w, y);
    glTexCoord2f(u1, v1); glVertex2f(x + w, y + h);
    glTexCoord2f(u0, v1); glVertex2f(x, y + h);
    glEnd();
}

static void gl_pinta(int i, int subir) {
    int vw, vh, ww, wh;
    SDL_GL_GetDrawableSize(ventana, &vw, &vh);  // en píxeles (con pantallas HiDPI no es lo mismo que los puntos)
    SDL_GetWindowSize(ventana, &ww, &wh);
    if (ww <= 0 || wh <= 0) return;
    int e = video_escala(), iw = 256 * e, ih = 384 * e;
    const uint32_t *px = e > 1 ? marcos[i].hd : marcos[i].baja;
    glBindTexture(GL_TEXTURE_2D, tex_juego);
    if (tex_w != iw || tex_h != ih) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        GLint filtro = e > 1 ? GL_LINEAR : GL_NEAREST;  // con reescalado se reduce: suave; sin él, píxeles nítidos
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filtro);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filtro);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, iw, ih, 0, GL_BGRA, GL_UNSIGNED_BYTE, px);
        tex_w = iw; tex_h = ih;
    } else if (subir) {
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, iw, ih, GL_BGRA, GL_UNSIGNED_BYTE, px);
    }
    glViewport(0, 0, vw, vh);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, ww, wh, 0, -1, 1);  // en puntos de la ventana, como el ratón
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_TEXTURE_2D);
    glColor4f(1, 1, 1, 1);
    EnterCriticalSection(&cs_destino);
    float x = (float)dst_x, y = (float)dst_y, w = (float)dst_w, h = (float)dst_h;
    float ox = (float)ov_x, oy = (float)ov_y, ow = (float)ov_w, oh = (float)ov_h;
    int lado = pantalla_completa, al_lado = disposicion;
    LeaveCriticalSection(&cs_destino);
    if (al_lado) {  // la de arriba a todo el alto; la táctil a su derecha, abajo, o superpuesta con un borde negro
        gl_rect(x, y, al_lado == 2 ? w : ox - x, h, 0, 0, 1, 0.5f);
        if (al_lado == 2) {
            float bo = ow / 100 + 2;
            glDisable(GL_TEXTURE_2D);
            glColor4f(0, 0, 0, 1);
            gl_rect(ox - bo, oy - bo, ow + 2 * bo, oh + 2 * bo, 0, 0, 0, 0);
            glColor4f(1, 1, 1, 1);
            glEnable(GL_TEXTURE_2D);
        }
        gl_rect(ox, oy, ow, oh, 0, 0.5f, 1, 1);
    } else if (lado) {  // pantalla de arriba a la izquierda, táctil a la derecha
        gl_rect(x, y, w / 2, h, 0, 0, 1, 0.5f);
        gl_rect(x + w / 2, y, w / 2, h, 0, 0.5f, 1, 1);
    } else {
        gl_rect(x, y, w, h, 0, 0, 1, 1);
    }
    menu_pinta(ww, wh, vw, vh);  // el menú de ajustes y el contador de FPS, si toca
    SDL_GL_SwapWindow(ventana);  // espera al refresco del monitor
}

static volatile int g_vsync = 1;
int ventana_vsync(void) { return g_vsync; }
void ventana_pon_vsync(int si) { g_vsync = si ? 1 : 0; }

static DWORD WINAPI hilo_pinta(LPVOID p) {
    (void)p;
    SDL_GL_MakeCurrent(ventana, contexto);
    int vsync_aplicado = -1;
    glGenTextures(1, &tex_juego);
    if (!menu_inicia()) fprintf(stderr, "[window] failed to initialize settings menu\n");
    int subido = -1;
    int64_t ts_subido = 0;
    for (;;) {
        if (vsync_aplicado != g_vsync) {
            vsync_aplicado = g_vsync;
            if (SDL_GL_SetSwapInterval(vsync_aplicado))
                fprintf(stderr, "[window] swap interval %d: %s\n", vsync_aplicado, SDL_GetError());
        }
        int i = elige_marco();
        if (i < 0) { Sleep(1); continue; }
        int nuevo = i != subido || marco_ts[i] != ts_subido;
        if (!nuevo && !menu_abierto()) { Sleep(1); continue; }
        gl_pinta(i, nuevo);
        if (nuevo) InterlockedIncrement(&enseñadas);
        subido = i;
        ts_subido = marco_ts[i];
    }
    return 0;
}

static int modo_pantalla;        // 0 = Windowed, 1 = Borderless Windowed, 2 = Fullscreen
static volatile int pide_modo = -1;
int ventana_pantalla_completa(void) { return pantalla_completa; }
void ventana_pide_pantalla_completa(int si) { pide_modo = si ? 1 : 0; }
int ventana_modo_pantalla(void) { return modo_pantalla; }
void ventana_pon_modo_pantalla(int modo) { pide_modo = modo >= 0 && modo <= 2 ? modo : 0; }

static void aplica_modo_pantalla(int modo) {
    modo_pantalla = modo >= 0 && modo <= 2 ? modo : 0;
    pantalla_completa = modo_pantalla != 0;
    Uint32 flags = modo_pantalla == 1 ? SDL_WINDOW_FULLSCREEN_DESKTOP
                 : modo_pantalla == 2 ? SDL_WINDOW_FULLSCREEN : 0;
    SDL_SetWindowFullscreen(ventana, flags);
    calcula_destino();
}

static void cambia_pantalla_completa(void) {
    aplica_modo_pantalla(modo_pantalla ? 0 : 1);
}

// Al lado: la ventana en 16:9 con el mismo alto; superpuesta, 512x384 (en las dos, la de arriba al doble); las dos
// iguales, como al principio
static int ancho_ventana(void) {
    return disposicion == 1 ? (384 * ESCALA * 16 + 8) / 9 : (disposicion == 2 ? 512 : 256) * ESCALA;
}
static void cambia_disposicion(int d) {
    disposicion = d;
    if (!pantalla_completa) SDL_SetWindowSize(ventana, ancho_ventana(), 384 * ESCALA);
    calcula_destino();
}

static SDL_Window *ventana3d;
static SDL_GLContext contexto3d;
int ventana_gl3d(void) { return contexto3d && !SDL_GL_MakeCurrent(ventana3d, contexto3d); }

void apunta_fallo(const char *que);  // main_mkds.c: en fallos.txt

static void falla_ventana(const char *que) {
    char t[512];
    snprintf(t, sizeof t, "[window] %s: %s", que, SDL_GetError());
    fprintf(stderr, "%s\n", t);
    apunta_fallo(t);
    exit(1);
}

static void inicia_ventana(void);
void ventana_inicia(void) {
    InitializeCriticalSection(&cs_marcos);
    InitializeCriticalSection(&cs_destino);
    if (getenv("MKDS_OCULTO")) { oculto = 1; return; }
    en_principal(inicia_ventana);
}

static void inicia_ventana(void) {
    // El mando también sin el foco: en macOS la ventana, abierta desde el launcher o la Terminal, a veces no lo
    // recibe, y SDL no hacía caso al mando hasta pinchar en ella (vídeo de macOS del 12/11)
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER)) falla_ventana("SDL");
    pp_video = 1;
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    const char *e;
    if ((e = getenv("PTA_SCREEN_LAYOUT")) || (e = getenv("MKDS_DISPOSICION"))) disposicion = atoi(e);
    if (disposicion < 0 || disposicion > 2) disposicion = 1;
    if ((e = getenv("PTA_INTEGER_SCALING")) || (e = getenv("MKDS_ESCALA_ENTERA"))) escala_entera = atoi(e) != 0;
    if ((e = getenv("PTA_VSYNC")) || (e = getenv("MKDS_VSYNC"))) g_vsync = atoi(e) != 0;
    ventana = SDL_CreateWindow("Pokemon Typing Adventure Recompiled", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                               ancho_ventana(), 384 * ESCALA,
                               SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI);
    if (!ventana) falla_ventana("could not open window");
    SDL_RaiseWindow(ventana);  // delante y con el foco, para que el teclado vaya sin pinchar en ella
    SDL_StartTextInput();      // enable layout-independent universal PC keyboard input
    contexto = SDL_GL_CreateContext(ventana);
    if (!contexto) falla_ventana("OpenGL context unavailable");
    SDL_GL_MakeCurrent(ventana, NULL);  // lo usa el hilo del pintor
    // El 3D por la GPU (gpu3d_gl.c) va en su propio contexto, del hilo de pintar el 3D, pero la ventana se crea aquí: en
    // macOS solo se puede en el hilo principal
    ventana3d = SDL_CreateWindow("", 0, 0, 16, 16, SDL_WINDOW_OPENGL | SDL_WINDOW_HIDDEN);
    if (ventana3d) {
        contexto3d = SDL_GL_CreateContext(ventana3d);
        SDL_GL_MakeCurrent(ventana3d, NULL);
    }
    calcula_destino();
    if ((e = getenv("PTA_DISPLAY_MODE")) || (e = getenv("MKDS_MODO_PANTALLA"))) aplica_modo_pantalla(atoi(e));
    else if (getenv("MKDS_PANTALLA_COMPLETA") && atoi(getenv("MKDS_PANTALLA_COMPLETA"))) aplica_modo_pantalla(1);
    for (int i = 0; i < SDL_NumJoysticks(); i++)
        if (SDL_IsGameController(i)) SDL_GameControllerOpen(i);
    CreateThread(NULL, 0, hilo_pinta, NULL, 0, NULL);
}

// MKDS_GRABA=portada.mp4: graba el vídeo de la portada del launcher (ver ventana.c)
static void graba_portada(const uint32_t *hd, const uint32_t *baja, int e) {
    static int listo, carreras_max, carrera, fotogramas, fuera = 1000;
    static FILE *ff;
    if (!listo) {
        listo = 1;
        const char *ruta = getenv("MKDS_GRABA");
        if (!ruta) return;
        carreras_max = getenv("MKDS_GRABA_CARRERAS") ? atoi(getenv("MKDS_GRABA_CARRERAS")) : 7;
        char orden[1024];
        snprintf(orden, sizeof orden,
                 "ffmpeg -v error -y -f rawvideo -pixel_format bgra -video_size %dx%d -framerate 60 -i - "
                 "-vf \"scale=1152:864:flags=lanczos,format=yuv420p\" -c:v libx264 -preset veryfast -crf 20 "
                 "-movflags +faststart -an \"%s\"", 256 * e, 192 * e, ruta);
        ff = popen(orden, "w");
    }
    if (!ff) return;
    if (gx_polis() <= 50) { fuera++; return; }
    if (fuera >= 120) { carrera++; fotogramas = 0; }
    fuera = 0;
    fotogramas++;
    if (fotogramas > 300 && fotogramas <= 300 + 900)
        fwrite(e > 1 ? hd : baja, 4, (size_t)256 * e * 192 * e, ff);
    if (carrera >= carreras_max && fotogramas == 300 + 900) {
        pclose(ff);
        fprintf(stderr, "[mkds] portada grabada: %d carreras\n", carrera);
        ExitProcess(0);
    }
}

void ventana_guarda_bmp_de(const char *ruta, const uint32_t *px, int e);
static void guarda_intermedia(void) {
    static int listo, n, desde, hasta = 1 << 30;  // MKDS_CAPTURA_TODO_RANGO="desde,hasta" (nº de imagen)
    static const char *dir;
    if (!listo) {
        listo = 1;
        dir = getenv("MKDS_CAPTURA_TODO");
        if (getenv("MKDS_CAPTURA_TODO_RANGO")) sscanf(getenv("MKDS_CAPTURA_TODO_RANGO"), "%d,%d", &desde, &hasta);
    }
    if (!dir) return;
    if (n < desde || n > hasta) { n++; return; }
    char ruta[512];
    snprintf(ruta, sizeof ruta, "%s/t_%06d.bmp", dir, n++);
    int e = video_escala();
    ventana_guarda_bmp_de(ruta, e > 1 ? marcos[i_reservada].hd : marcos[i_reservada].baja, e);
}

// una imagen libre de la cola (nunca la que está enseñando el pintor)
static Marco *reserva(void) {
    EnterCriticalSection(&cs_marcos);
    int i = i_escribe;
    if (i == i_viendo) i = (i + 1) % NM;
    i_escribe = (i + 1) % NM;
    marco_ts[i] = 0;
    i_reservada = i;
    LeaveCriticalSection(&cs_marcos);
    return &marcos[i];
}

static void publica(int64_t ts) {
    EnterCriticalSection(&cs_marcos);
    marco_ts[i_reservada] = ts ? ts : 1;
    LeaveCriticalSection(&cs_marcos);
}

uint32_t *ventana_reserva_intermedia(void) {
    Marco *m = reserva();
    return video_escala() > 1 ? m->hd : m->baja;
}
void ventana_publica_intermedia(int64_t ts) {
    guarda_intermedia();  // pruebas (MKDS_CAPTURA_TODO): también con ventana
    if (oculto) return;
    publica(ts);
}

void ventana_muestra_en(const uint32_t *arriba, const uint32_t *abajo, int64_t ts);
void ventana_muestra(const uint32_t *arriba, const uint32_t *abajo) { ventana_muestra_en(arriba, abajo, 0); }

void ventana_muestra_en(const uint32_t *arriba, const uint32_t *abajo, int64_t ts) {
    Marco *m = reserva();
    memcpy(m->baja, arriba, 256 * 192 * 4);
    memcpy(m->baja + 256 * 192, abajo, 256 * 192 * 4);
    int e = video_escala();
    if (e > 1) {
        size_t n = (size_t)256 * e * 192 * e;
        memcpy(m->hd, video_hd(0), n * 4);
        memcpy(m->hd + n, video_hd(1), n * 4);
    }
    ultimo = m;
    guarda_intermedia();  // pruebas (MKDS_CAPTURA_TODO): también con ventana
    publica(ts ? ts : reloj());
    graba_portada(m->hd, m->baja, e);
    if (oculto) return;
    repe_frame(arriba, abajo);
}

static volatile int g_binds[PTA_BIND_N] = {SDLK_ESCAPE, SDLK_F2, SDLK_RCTRL, SDLK_END};
static volatile int g_captura_bind = -1;
static Uint32 g_bind_ts = 0;

int ventana_tecla_bind(int accion) {
    return (accion >= 0 && accion < PTA_BIND_N) ? g_binds[accion] : 0;
}
void ventana_pon_tecla_bind(int accion, int key) {
    if (accion >= 0 && accion < PTA_BIND_N && key > 0) g_binds[accion] = key;
}
void ventana_nombre_tecla(int key, char *buf, int n) {
    if (!buf || n <= 0) return;
    const char *nom = key > 0 ? SDL_GetKeyName((SDL_Keycode)key) : NULL;
    snprintf(buf, (size_t)n, "%s", (nom && nom[0]) ? nom : "Unbound");
}
void ventana_inicia_captura_tecla(int accion) {
    g_captura_bind = (accion >= 0 && accion < PTA_BIND_N) ? accion : -1;
}
int ventana_capturando_tecla(void) { return g_captura_bind; }
void ventana_resetea_teclas(void) {
    g_binds[PTA_BIND_HOME] = SDLK_ESCAPE;
    g_binds[PTA_BIND_FN] = SDLK_F2;
    g_binds[PTA_BIND_POUND] = SDLK_RCTRL;
    g_binds[PTA_BIND_EURO] = SDLK_END;
    g_captura_bind = -1;
}

static int pta_special_key(SDL_Keycode k, SDL_Scancode sc, SDL_Keymod mod) {
    uint8_t m = 0;
    if (mod & KMOD_SHIFT) m |= 1;
    if (mod & KMOD_RALT) m |= 2;
    if ((int)k == g_binds[PTA_BIND_HOME]) { pta_kbd_push(PTA_KEY_HOME, m); return 1; }
    if ((int)k == g_binds[PTA_BIND_FN]) { pta_kbd_push(PTA_KEY_FN, m); return 1; }
    if ((int)k == g_binds[PTA_BIND_POUND]) { pta_kbd_push(0x00A3u, m); return 1; }
    if ((int)k == g_binds[PTA_BIND_EURO]) { pta_kbd_push(0x20ACu, m); return 1; }
    switch (k) {
    case SDLK_RETURN: case SDLK_KP_ENTER: pta_kbd_push(PTA_KEY_ENTER, m); break;
    case SDLK_BACKSPACE: pta_kbd_push(PTA_KEY_BACKSPACE, m); break;
    case SDLK_TAB: pta_kbd_push(PTA_KEY_TAB, m); break;
    case SDLK_UP: pta_kbd_push(PTA_KEY_UP, m); break;
    case SDLK_DOWN: pta_kbd_push(PTA_KEY_DOWN, m); break;
    case SDLK_LEFT: pta_kbd_push(PTA_KEY_LEFT, m); break;
    case SDLK_RIGHT: pta_kbd_push(PTA_KEY_RIGHT, m); break;
    case SDLK_HOME:
    case SDLK_ESCAPE:
    case SDLK_LGUI:
    case SDLK_RGUI:
        pta_kbd_push(PTA_KEY_HOME, m); break;
    case SDLK_LCTRL:
        pta_kbd_push(PTA_KEY_CTRL, m); break;
    case SDLK_LALT:
        pta_kbd_push(PTA_KEY_LALT, m); break;
    case SDLK_RALT:
        pta_kbd_push(PTA_KEY_RALT, m); break;
    case SDLK_LSHIFT:
        pta_kbd_push(PTA_KEY_LSHIFT, m); break;
    case SDLK_RSHIFT:
        pta_kbd_push(PTA_KEY_RSHIFT, m); break;
    case SDLK_INSERT:
    case SDLK_DELETE:
    case SDLK_APPLICATION:
    case SDLK_MENU:
    case SDLK_SLEEP:
    case SDLK_F2:
    case SDLK_F3:
    case SDLK_F4:
    case SDLK_F5:
    case SDLK_F6:
    case SDLK_F7:
    case SDLK_F8:
    case SDLK_F9:
    case SDLK_F12:
        pta_kbd_push(PTA_KEY_FN, m); break;
    case SDLK_CAPSLOCK: pta_kbd_push(PTA_KEY_CAPSLOCK, m); break;
    case SDLK_UNKNOWN:
        // On many Linux laptops, the hardware Fn key emits XF86WakeUp (evdev 143) -> SDLK_UNKNOWN
        if (sc != SDL_SCANCODE_UNKNOWN) pta_kbd_push(PTA_KEY_FN, m);
        break;
    default:
        if (sc == SDL_SCANCODE_SLEEP || sc == SDL_SCANCODE_MENU || sc == SDL_SCANCODE_APPLICATION)
            pta_kbd_push(PTA_KEY_FN, m);
        break;
    }
    return 0;
}

static void tecla(SDL_Keycode k, int pulsada) {
    // Only map non-typing keys to DS buttons so normal typing never triggers DS face buttons!
    (void)k; (void)pulsada;
}

static void raton(int mx, int my, int pulsado) {
    EnterCriticalSection(&cs_destino);
    int x0 = dst_x, y0 = dst_y, w = dst_w, h = dst_h;
    int ox = ov_x, oy = ov_y, ow = ov_w, oh = ov_h;
    LeaveCriticalSection(&cs_destino);
    if (w <= 0 || h <= 0) return;
    int x, y;
    if (disposicion) {  // la táctil es su recuadro
        if (ow <= 0 || oh <= 0) return;
        x = mx < ox ? -1 : (mx - ox) * 256 / ow;
        y = my < oy ? -1 : (my - oy) * 192 / oh;
    } else if (pantalla_completa) {  // la táctil es la mitad derecha
        x = (mx - x0) * 512 / w - 256;
        y = (my - y0) * 192 / h;
    } else {
        x = (mx - x0) * 256 / w;
        y = (my - y0) * 384 / h - 192;
    }
    if (pulsado && x >= 0 && x < 256 && y >= 0 && y < 192) {
        g_lapiz_x = x;
        g_lapiz_y = y;
        g_lapiz = 1;
    } else {
        g_lapiz = 0;
    }
}

// los mandos conectados (para el menú): se apuntan aquí, en el hilo de la ventana (SDL no es de varios hilos)
static char nombres_mandos[8][64];
static volatile int n_mandos;
int ventana_mandos(char nombres[][64], int max) {
    int n = n_mandos < max ? n_mandos : max;
    for (int i = 0; i < n; i++) memcpy(nombres[i], nombres_mandos[i], 64);
    return n;
}

static int tecla_menu(SDL_Keycode k) {
    switch (k) {
    case SDLK_TAB: return MT_TAB;
    case SDLK_LEFT: return MT_IZQ;
    case SDLK_RIGHT: return MT_DER;
    case SDLK_UP: return MT_ARRIBA;
    case SDLK_DOWN: return MT_ABAJO;
    case SDLK_HOME: return MT_INICIO;
    case SDLK_END: return MT_FIN;
    case SDLK_BACKSPACE: return MT_BORRAR;
    case SDLK_DELETE: return MT_SUPR;
    case SDLK_RETURN: case SDLK_KP_ENTER: return MT_ENTER;
    case SDLK_ESCAPE: return MT_ESC;
    case SDLK_LCTRL: case SDLK_RCTRL: return MT_CTRL;
    case SDLK_LSHIFT: case SDLK_RSHIFT: return MT_SHIFT;
    }
    return 0;
}

// texto escrito (UTF-8) letra a letra para el menú
static void texto_menu(const char *s) {
    const unsigned char *p = (const unsigned char *)s;
    while (*p) {
        unsigned c = *p++;
        int mas = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        c &= mas == 3 ? 0x07 : mas == 2 ? 0x0F : mas == 1 ? 0x1F : 0x7F;
        while (mas-- && (*p & 0xC0) == 0x80) c = c << 6 | (*p++ & 0x3F);
        menu_caracter(c);
    }
}

// Mandos: se suman a lo que se pulse en el teclado
static void lee_mandos(uint16_t *in, uint16_t *xy, int *combo) {
    *in = 0x3FF;
    *xy = 3;
    *combo = 0;
    int n = 0;
    for (int i = 0; i < SDL_NumJoysticks(); i++) {
        SDL_GameController *m = SDL_GameControllerFromInstanceID(SDL_JoystickGetDeviceInstanceID(i));
        if (!m) continue;
        if (n < 8) snprintf(nombres_mandos[n++], 64, "%s", SDL_GameControllerName(m) ? SDL_GameControllerName(m) : "?");
        const int zona = 12000;
        int lx = SDL_GameControllerGetAxis(m, SDL_CONTROLLER_AXIS_LEFTX);
        int ly = SDL_GameControllerGetAxis(m, SDL_CONTROLLER_AXIS_LEFTY);
#define B(b) SDL_GameControllerGetButton(m, SDL_CONTROLLER_BUTTON_##b)
        struct { int pulsado, bit; } t[] = {  // la cruceta
            {B(DPAD_RIGHT) || lx > zona, 4}, {B(DPAD_LEFT) || lx < -zona, 5},
            {B(DPAD_UP) || ly < -zona, 6}, {B(DPAD_DOWN) || ly > zona, 7},
        };
        for (int k = 0; k < 4; k++)
            if (t[k].pulsado) *in &= (uint16_t)~(1u << t[k].bit);
        struct { int pulsado, fisico; } f[] = {  // los botones, por posición (menu.h)
            {B(A), MF_ABAJO}, {B(B), MF_DERECHA}, {B(X), MF_IZQUIERDA}, {B(Y), MF_ARRIBA},
            {B(LEFTSHOULDER), MF_LB}, {B(RIGHTSHOULDER), MF_RB},
            {SDL_GameControllerGetAxis(m, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 8000, MF_LT},
            {SDL_GameControllerGetAxis(m, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 8000, MF_RT},
            {B(BACK), MF_SELECT}, {B(START), MF_START},
        };
        unsigned fis = 0;
        for (int k = 0; k < MF_N; k++)
            if (f[k].pulsado) fis |= 1u << f[k].fisico;
        mando_botones(fis, in, xy);
        if (B(LEFTSTICK) && B(RIGHTSTICK)) *combo = 1;  // L3 + R3: menú de ajustes
#undef B
    }
    n_mandos = n;
}

static void mensajes(void);
void ventana_mensajes(void) { en_principal(mensajes); }

static void mensajes(void) {
    uint16_t mando_in = 0x3FF, mando_xy = 3;
    int combo = 0;
    if (!oculto) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            int menu = menu_abierto();
            switch (e.type) {
            case SDL_QUIT: ExitProcess(0);
            case SDL_KEYDOWN:
                if (e.key.keysym.sym == SDLK_F1) {
                    if (!e.key.repeat) { g_captura_bind = -1; menu_alterna(); }
                    break;
                }
                // En el Mac las teclas F son de brillo, volumen... (y F11 enseña el escritorio): Cmd + , abre el menú
                // de ajustes, como en las aplicaciones del Mac; Cmd + Ctrl + F o Alt + Enter, la pantalla completa.
                // Con keysym.mod (las teclas que había al pulsar): con SDL_GetModState se perdía la primera pulsación
                if (e.key.keysym.sym == SDLK_COMMA && (e.key.keysym.mod & KMOD_GUI)) {
                    if (!e.key.repeat) { g_captura_bind = -1; menu_alterna(); }
                    break;
                }
                if (menu) {
                    if (g_captura_bind >= 0) {
                        if (!e.key.repeat && e.key.keysym.sym != SDLK_UNKNOWN) {
                            g_binds[g_captura_bind] = (int)e.key.keysym.sym;
                            g_captura_bind = -1;
                        }
                        break;
                    }
                    if (tecla_menu(e.key.keysym.sym)) menu_tecla(tecla_menu(e.key.keysym.sym), 1);
                    break;
                }
                if (e.key.keysym.sym == SDLK_F11 ||
                    (e.key.keysym.sym == SDLK_f && (e.key.keysym.mod & KMOD_GUI) && (e.key.keysym.mod & KMOD_CTRL)) ||
                    (e.key.keysym.sym == SDLK_RETURN && (e.key.keysym.mod & KMOD_ALT))) {
                    if (!e.key.repeat) cambia_pantalla_completa();
                } else if (e.key.keysym.sym == SDLK_F10) {
                    if (!e.key.repeat) repe_guarda();
                } else {
                    if (pta_special_key(e.key.keysym.sym, e.key.keysym.scancode, (SDL_Keymod)e.key.keysym.mod))
                        g_bind_ts = e.key.timestamp;
                }
                break;
            case SDL_KEYUP:
                if (tecla_menu(e.key.keysym.sym)) menu_tecla(tecla_menu(e.key.keysym.sym), 0);
                tecla(e.key.keysym.sym, 0);
                break;
            case SDL_TEXTINPUT:
                if (menu) {
                    if (g_captura_bind < 0) texto_menu(e.text.text);
                } else if (e.text.timestamp != g_bind_ts) {
                    pta_kbd_push_text(e.text.text);
                }
                break;
            case SDL_MOUSEWHEEL: menu_rueda((float)e.wheel.y); break;
            case SDL_MOUSEBUTTONDOWN:
                if (menu) { menu_raton((float)e.button.x, (float)e.button.y); menu_boton(e.button.button == SDL_BUTTON_LEFT ? 0 : 1, 1); }
                else if (e.button.button == SDL_BUTTON_LEFT) raton(e.button.x, e.button.y, 1);
                break;
            case SDL_MOUSEMOTION:
                if (menu) menu_raton((float)e.motion.x, (float)e.motion.y);
                else if (e.motion.state & SDL_BUTTON_LMASK) raton(e.motion.x, e.motion.y, 1);
                break;
            case SDL_MOUSEBUTTONUP:
                menu_boton(e.button.button == SDL_BUTTON_LEFT ? 0 : 1, 0);
                if (e.button.button == SDL_BUTTON_LEFT) raton(e.button.x, e.button.y, 0);
                break;
            case SDL_WINDOWEVENT: if (e.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) calcula_destino(); break;
            case SDL_CONTROLLERDEVICEADDED: SDL_GameControllerOpen(e.cdevice.which); break;
            }
        }
        if (titulo_nuevo) { titulo_nuevo = 0; SDL_SetWindowTitle(ventana, titulo); }
        lee_mandos(&mando_in, &mando_xy, &combo);
    }
    static int combo_antes;  // L3 + R3: abre o cierra el menú
    if (combo && !combo_antes) menu_alterna();
    combo_antes = combo;
    if (pide_modo >= 0) {
        if (pide_modo != modo_pantalla) aplica_modo_pantalla(pide_modo);
        pide_modo = -1;
    }
    if (pide_disp >= 0) {
        if (pide_disp != disposicion) cambia_disposicion(pide_disp);
        pide_disp = -1;
    }
    if (pide_entera >= 0) {
        if (pide_entera != escala_entera) { escala_entera = pide_entera; calcula_destino(); }
        pide_entera = -1;
    }
    if (menu_abierto()) {  // el menú se queda los botones; el juego no ve nada pulsado
        menu_mando(mando_in);
        g_keyinput = g_guion_in;
        g_keyxy = g_guion_xy;
        g_lapiz = 0;
        return;
    }
    g_keyinput = teclado_in & mando_in & g_guion_in;
    g_keyxy = (uint16_t)(teclado_xy & mando_xy & g_guion_xy);
}

static void escribe_bmp(const char *ruta, const uint32_t *px, int e) {
    FILE *f = fopen(ruta, "wb");
    if (!f) return;
    uint32_t tam = 54 + 256 * 384 * 4 * (uint32_t)(e * e);
    uint8_t cab[54] = {'B', 'M'};
    memcpy(cab + 2, &tam, 4);
    uint32_t off = 54, cab_tam = 40, ancho = 256 * (uint32_t)e, planos_bits = 1 | (32 << 16);
    int32_t alto = -384 * e;
    memcpy(cab + 10, &off, 4);
    memcpy(cab + 14, &cab_tam, 4);
    memcpy(cab + 18, &ancho, 4);
    memcpy(cab + 22, &alto, 4);
    memcpy(cab + 26, &planos_bits, 4);
    fwrite(cab, 1, 54, f);
    fwrite(px, 4, (size_t)256 * 384 * e * e, f);
    fclose(f);
}

// Para guardar una captura (MKDS_CAPTURA=archivo.bmp)
void ventana_guarda_bmp(const char *ruta) {
    int e = video_escala();  // con reescalado, a tamaño grande
    escribe_bmp(ruta, e > 1 ? ultimo->hd : ultimo->baja, e);
}

void ventana_guarda_bmp_de(const char *ruta, const uint32_t *px, int e) { escribe_bmp(ruta, px, e); }

// Contador de FPS en el título de la ventana (lo pone ventana_mensajes: SDL quiere el hilo de la ventana)
void ventana_titulo_fps(int fps, int fps3d) {
    int pantalla = (int)InterlockedExchange(&enseñadas, 0);
    menu_pon_fps(fps, fps3d, pantalla);
    if (oculto || !ventana) return;
    const char *av = repe_aviso();
    if (av) snprintf(titulo, sizeof titulo, "Pokemon Typing Adventure Recompiled  -  %s", av);
    else snprintf(titulo, sizeof titulo, "Pokemon Typing Adventure Recompiled  -  %d FPS", fps);
    titulo_nuevo = 1;
}
