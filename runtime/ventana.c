// Ventana de Windows con las dos pantallas de la DS (una encima de otra, x2)
// y la entrada: teclado como botones, ratón como lápiz en la pantalla de abajo.
//
// Controles:  flechas = cruceta   X = A   Z = B   S = X   A = Y
//             Q = L   W = R   Enter = Start   Retroceso = Select   F11 = pantalla completa
//             F10 = guardar los últimos 30 segundos en vídeo (repeticiones/)   F1 = menú de ajustes
// Mando (XInput): A = A, B = B, Y (arriba) = X, X (izquierda) = Y, LB/LT = L, RB/RT = R, Start,
//                 Back = Select, cruceta o stick izquierdo; L3 + R3 = menú de ajustes
// Mando de PS5/PS4 (leído directamente por USB o Bluetooth): X = A, círculo = B,
//                 cuadrado = Y, triángulo = X, L1/L2 = L, R1/R2 = R, Options = Start, Create = Select
// Los botones (no la cruceta) se pueden cambiar en el menú, F1 > Mandos (mando_botones, menu.cpp)
#include <windows.h>
#include <xinput.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <stdint.h>
#include <stdio.h>
#include <wchar.h>
#include <stdlib.h>
#include <GL/gl.h>
#include "video.h"
#include "menu.h"
#include "keyboard_pta.h"
#ifndef GL_BGRA_EXT
#define GL_BGRA_EXT 0x80E1
#endif
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif

const char *repe_aviso(void);  // repeticion.c

#define ESCALA 2

volatile uint16_t g_keyinput = 0x3FF;
volatile uint16_t g_keyxy = 0x3;
volatile int g_lapiz, g_lapiz_x, g_lapiz_y;

static HWND ventana;
// Las imágenes se pintan en un hilo aparte (hilo_pinta), con OpenGL y al ritmo del monitor. Van por una cola de
// NM imágenes, cada una con la hora a la que toca enseñarla (QueryPerformanceCounter): así caben las imágenes
// intermedias (MKDS_FPS: 120, 180 o 240) repartidas entre dos fotogramas del juego. El pintor enseña en cada
// refresco la más nueva cuya hora ya ha llegado; si va tarde, se salta las que sobran. El juego nunca espera.
typedef struct { uint32_t baja[256 * 384]; uint32_t hd[1024 * 1536]; } Marco;
#define NM 8
static Marco marcos[NM];
static int64_t marco_ts[NM];   // cuándo enseñarla; 0 = aún no está lista
static int i_escribe;          // la siguiente que se rellena
static volatile int i_viendo = -1;  // la que tiene el pintor (no se toca)
static volatile LONG enseñadas;     // imágenes distintas enseñadas (para el título: las que se ven por segundo)
static int i_reservada;
static const Marco *ultimo = &marcos[0];  // la última imagen del juego completa (para las capturas en BMP)
static CRITICAL_SECTION cs_marcos, cs_gdi;
static HANDLE ev_pintar;
static uint32_t *imagen = marcos[0].baja;  // la que pinta compone()
static BITMAPINFO bmi;
static uint16_t teclado_in = 0x3FF, teclado_xy = 3;  // estado del teclado (0 = pulsado)
static DWORD WINAPI hilo_mando_ps(LPVOID p);
// Dónde se dibuja la imagen dentro de la ventana (cambia en pantalla completa)
static int dst_x, dst_y, dst_w = 256 * ESCALA, dst_h = 384 * ESCALA;
static int pantalla_completa;
// En pantalla completa: las dos pantallas lado a lado (principal a la izquierda, táctil a la derecha)
static uint32_t imagen_lado[512 * 192];
static BITMAPINFO bmi_lado;
static RECT rect_normal;
// Reescalado (MKDS_ESCALA > 1): la misma imagen a tamaño grande, con el 3D pintado a más resolución
int video_escala(void);
const uint32_t *video_hd(int abajo);
static uint32_t *imagen_hd = marcos[0].hd, imagen_lado_hd[2048 * 768];
static BITMAPINFO bmi_hd, bmi_lado_hd, bmi_una, bmi_una_hd;  // _una: una sola pantalla (256x192)
static LONG estilo_normal;
// Disposición de las pantallas (DISPOSICION en ajustes.ini, menú F1): 0 las dos iguales (una sobre otra en ventana,
// lado a lado en pantalla completa); 1 la de arriba con todo el alto y la táctil al lado, a un tercio de su tamaño y
// abajo a la derecha: juntas son 16:9, como un monitor normal; 2 la de arriba entera y la táctil pequeña superpuesta
// en esa esquina (issue #11). En la 1 y la 2 la táctil va en ov_* (dentro de dst_*)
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
    RECT r;
    GetClientRect(ventana, &r);
    int w = r.right, h = r.bottom;
    if (w <= 0 || h <= 0) return;
    if (escala_entera) {
        if (disposicion == 1) {
            int k = w / 342;
            if (h / 192 < k) k = h / 192;
            if (k < 1) k = 1;
            int top_w = 256 * k, top_h = 192 * k;
            int bot_k = (w - top_w) / 256;
            if (bot_k > k) bot_k = k;
            if (bot_k < 1) {
                ov_w = (w - top_w > 0) ? (w - top_w) : (top_w / 3);
                ov_h = ov_w * 3 / 4;
            } else {
                ov_w = 256 * bot_k;
                ov_h = 192 * bot_k;
            }
            dst_w = top_w + ov_w;
            dst_h = top_h;
            dst_x = (w - dst_w) / 2;
            dst_y = (h - dst_h) / 2;
            ov_x = dst_x + top_w;
            ov_y = dst_y + dst_h - ov_h;
        } else if (disposicion == 2) {
            int k = w / 256;
            if (h / 192 < k) k = h / 192;
            if (k < 1) k = 1;
            dst_w = 256 * k;
            dst_h = 192 * k;
            dst_x = (w - dst_w) / 2;
            dst_y = (h - dst_h) / 2;
            int bk = k >= 3 ? k / 3 : 1;
            ov_w = 256 * bk;
            ov_h = 192 * bk;
            if (ov_w > dst_w / 2) { ov_w = dst_w / 3; ov_h = ov_w * 3 / 4; }
            int m = dst_w / 80;
            ov_x = dst_x + dst_w - ov_w - m;
            ov_y = dst_y + dst_h - ov_h - m;
        } else {
            int bw = pantalla_completa ? 512 : 256;
            int bh = pantalla_completa ? 192 : 384;
            int k = w / bw;
            if (h / bh < k) k = h / bh;
            if (k < 1) k = 1;
            dst_w = bw * k;
            dst_h = bh * k;
            dst_x = (w - dst_w) / 2;
            dst_y = (h - dst_h) / 2;
            ov_x = dst_x + dst_w / 2;
            ov_w = dst_w / 2;
            ov_h = dst_h;
            ov_y = dst_y;
        }
        return;
    }
    int iw = pantalla_completa ? 512 : 256, ih = pantalla_completa ? 192 : 384;  // tamaño de la imagen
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
}

// Tamaño de la ventana (sin pantalla completa): las dos iguales, 256x384; al lado, 16:9 con el mismo alto; superpuesta,
// 512x384 (en las dos últimas, la de arriba al doble)
static int ancho_ventana(void) {
    return disposicion == 1 ? (384 * ESCALA * 16 + 8) / 9 : (disposicion == 2 ? 512 : 256) * ESCALA;
}
static void ajusta_ventana(void) {
    if (pantalla_completa) return;
    RECT r = {0, 0, ancho_ventana(), 384 * ESCALA};
    AdjustWindowRect(&r, (DWORD)GetWindowLongW(ventana, GWL_STYLE), FALSE);
    SetWindowPos(ventana, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER);
}

static void compone(HDC dc) {  // dibuja todo (imagen, bandas, cartel) en dc
    RECT r;
    GetClientRect(ventana, &r);
    HBRUSH negro = (HBRUSH)GetStockObject(BLACK_BRUSH);
    RECT b1 = {0, 0, r.right, dst_y}, b2 = {0, dst_y + dst_h, r.right, r.bottom};
    RECT b3 = {0, dst_y, dst_x, dst_y + dst_h}, b4 = {dst_x + dst_w, dst_y, r.right, dst_y + dst_h};
    FillRect(dc, &b1, negro); FillRect(dc, &b2, negro); FillRect(dc, &b3, negro); FillRect(dc, &b4, negro);
    SetStretchBltMode(dc, COLORONCOLOR);
    int e = video_escala();
    if (disposicion) {  // la de arriba a todo el alto; la táctil a su derecha (encima de ella, negro) o superpuesta
        const uint32_t *px = e > 1 ? imagen_hd : imagen;
        const BITMAPINFO *b = e > 1 ? &bmi_una_hd : &bmi_una;
        StretchDIBits(dc, dst_x, dst_y, disposicion == 2 ? dst_w : ov_x - dst_x, dst_h, 0, 0, 256 * e, 192 * e, px, b,
                      DIB_RGB_COLORS, SRCCOPY);
        int bo = ov_w / 100 + 2;
        RECT hueco = {ov_x, dst_y, ov_x + ov_w, ov_y};
        RECT marco = {ov_x - bo, ov_y - bo, ov_x + ov_w + bo, ov_y + ov_h + bo};
        FillRect(dc, disposicion == 2 ? &marco : &hueco, negro);
        StretchDIBits(dc, ov_x, ov_y, ov_w, ov_h, 0, 0, 256 * e, 192 * e, px + (size_t)256 * 192 * e * e, b,
                      DIB_RGB_COLORS, SRCCOPY);
    } else if (e > 1 && pantalla_completa) {
        int an = 256 * e;
        for (int y = 0; y < 192 * e; y++) {
            memcpy(imagen_lado_hd + (size_t)y * an * 2, imagen_hd + (size_t)y * an, (size_t)an * 4);
            memcpy(imagen_lado_hd + (size_t)y * an * 2 + an, imagen_hd + (size_t)(192 * e + y) * an, (size_t)an * 4);
        }
        StretchDIBits(dc, dst_x, dst_y, dst_w, dst_h, 0, 0, 512 * e, 192 * e, imagen_lado_hd, &bmi_lado_hd,
                      DIB_RGB_COLORS, SRCCOPY);
    } else if (e > 1) {
        StretchDIBits(dc, dst_x, dst_y, dst_w, dst_h, 0, 0, 256 * e, 384 * e, imagen_hd, &bmi_hd, DIB_RGB_COLORS, SRCCOPY);
    } else if (pantalla_completa) {
        for (int y = 0; y < 192; y++) {  // izquierda: pantalla de arriba; derecha: la de abajo
            memcpy(imagen_lado + y * 512, imagen + y * 256, 256 * 4);
            memcpy(imagen_lado + y * 512 + 256, imagen + (192 + y) * 256, 256 * 4);
        }
        StretchDIBits(dc, dst_x, dst_y, dst_w, dst_h, 0, 0, 512, 192, imagen_lado, &bmi_lado, DIB_RGB_COLORS, SRCCOPY);
    } else {
        StretchDIBits(dc, dst_x, dst_y, dst_w, dst_h, 0, 0, 256, 384, imagen, &bmi, DIB_RGB_COLORS, SRCCOPY);
    }
    // cartel de la repetición instantánea, arriba en el centro de la imagen
    const char *av = repe_aviso();
    if (av) {
        wchar_t txt[128];
        MultiByteToWideChar(CP_UTF8, 0, av, -1, txt, 128);
        int alto = dst_h / (pantalla_completa ? 9 : 14);
        if (alto < 24) alto = 24;
        HFONT fuente = CreateFontW(alto * 6 / 10, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                                   CLEARTYPE_QUALITY, 0, L"Segoe UI");
        HGDIOBJ vieja = SelectObject(dc, fuente);
        SIZE tam;
        GetTextExtentPoint32W(dc, txt, (int)wcslen(txt), &tam);
        int ancho = tam.cx + alto;
        RECT caja = {dst_x + (dst_w - ancho) / 2, dst_y + alto / 3, dst_x + (dst_w + ancho) / 2, dst_y + alto / 3 + alto};
        HBRUSH fondo = CreateSolidBrush(RGB(20, 20, 30));
        HPEN borde = CreatePen(PS_SOLID, 3, RGB(255, 200, 40));
        HGDIOBJ vb = SelectObject(dc, fondo), vp = SelectObject(dc, borde);
        RoundRect(dc, caja.left, caja.top, caja.right, caja.bottom, alto / 2, alto / 2);
        SelectObject(dc, vb); SelectObject(dc, vp);
        DeleteObject(fondo); DeleteObject(borde);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        DrawTextW(dc, txt, -1, &caja, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, vieja);
        DeleteObject(fuente);
    }
}

// Doble búfer: se compone en una imagen invisible y se manda a la pantalla de una vez
// (si no, entre pintar el juego y pintar el cartel se ve un parpadeo).
static HDC mem_dc;
static HBITMAP mem_bmp;
static int mem_w, mem_h;

static void dibuja_en(HDC dc) {
    RECT r;
    GetClientRect(ventana, &r);
    if (r.right <= 0 || r.bottom <= 0) return;
    if (!mem_dc || mem_w != r.right || mem_h != r.bottom) {
        if (mem_bmp) DeleteObject(mem_bmp);
        if (!mem_dc) mem_dc = CreateCompatibleDC(dc);
        mem_bmp = CreateCompatibleBitmap(dc, r.right, r.bottom);
        SelectObject(mem_dc, mem_bmp);
        mem_w = r.right;
        mem_h = r.bottom;
    }
    compone(mem_dc);
    BitBlt(dc, 0, 0, mem_w, mem_h, mem_dc, 0, 0, SRCCOPY);
}

static void cambia_pantalla_completa(void) {
    if (!pantalla_completa) {
        GetWindowRect(ventana, &rect_normal);
        estilo_normal = GetWindowLongW(ventana, GWL_STYLE);
        MONITORINFO mi = {sizeof mi};
        GetMonitorInfoW(MonitorFromWindow(ventana, MONITOR_DEFAULTTONEAREST), &mi);
        SetWindowLongW(ventana, GWL_STYLE, (estilo_normal & ~(LONG)(WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX)) | WS_POPUP);
        SetWindowPos(ventana, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        pantalla_completa = 1;
    } else {
        SetWindowLongW(ventana, GWL_STYLE, estilo_normal);
        SetWindowPos(ventana, NULL, rect_normal.left, rect_normal.top, rect_normal.right - rect_normal.left,
                     rect_normal.bottom - rect_normal.top, SWP_FRAMECHANGED | SWP_NOZORDER | SWP_SHOWWINDOW);
        pantalla_completa = 0;
        ajusta_ventana();  // por si se cambió la disposición en pantalla completa
    }
    EnterCriticalSection(&cs_gdi);
    calcula_destino();
    LeaveCriticalSection(&cs_gdi);
    SetEvent(ev_pintar);
}

static void cambia_disposicion(int d) {
    disposicion = d;
    ajusta_ventana();
    EnterCriticalSection(&cs_gdi);
    calcula_destino();
    LeaveCriticalSection(&cs_gdi);
    SetEvent(ev_pintar);
}

void repe_frame(const uint32_t *arriba, const uint32_t *abajo);
void repe_guarda(void);
const char *repe_aviso(void);

static int oculto;
static double g_pinta_ms, g_pinta_max, g_hueco_max, g_subir_ms, g_subir_max;  // MKDS_MIDE
static int g_pinta_n, g_huecos_largos;
static int modo_pantalla;        // 0 = Windowed, 1 = Borderless Windowed, 2 = Fullscreen
static volatile int pide_modo = -1;
static volatile int g_vsync = 1;
int ventana_pantalla_completa(void) { return pantalla_completa; }
void ventana_pide_pantalla_completa(int si) { pide_modo = si ? 1 : 0; }
int ventana_modo_pantalla(void) { return modo_pantalla; }
void ventana_pon_modo_pantalla(int modo) { pide_modo = (modo >= 0 && modo <= 2) ? modo : 0; }
int ventana_vsync(void) { return g_vsync; }
void ventana_pon_vsync(int si) { g_vsync = si ? 1 : 0; }

static void aplica_modo_pantalla(int modo) {
    modo = (modo >= 0 && modo <= 2) ? modo : 0;
    int quiere_pc = modo != 0;
    modo_pantalla = modo;
    if (quiere_pc != (pantalla_completa != 0)) cambia_pantalla_completa();
}

static volatile int g_binds[PTA_BIND_N] = {VK_ESCAPE, VK_F2, VK_RCONTROL, VK_END};
static volatile int g_captura_bind = -1;
static int g_ignora_char = 0;

int ventana_tecla_bind(int accion) {
    return (accion >= 0 && accion < PTA_BIND_N) ? g_binds[accion] : 0;
}
void ventana_pon_tecla_bind(int accion, int key) {
    if (accion >= 0 && accion < PTA_BIND_N && key > 0) g_binds[accion] = key;
}
void ventana_nombre_tecla(int key, char *buf, int n) {
    if (!buf || n <= 0) return;
    switch (key) {
    case VK_ESCAPE: snprintf(buf, (size_t)n, "Escape"); return;
    case VK_RCONTROL: snprintf(buf, (size_t)n, "Right Ctrl"); return;
    case VK_LCONTROL: snprintf(buf, (size_t)n, "Left Ctrl"); return;
    case VK_RSHIFT: snprintf(buf, (size_t)n, "Right Shift"); return;
    case VK_LSHIFT: snprintf(buf, (size_t)n, "Left Shift"); return;
    case VK_RMENU: snprintf(buf, (size_t)n, "Right Alt"); return;
    case VK_LMENU: snprintf(buf, (size_t)n, "Left Alt"); return;
    case VK_END: snprintf(buf, (size_t)n, "End"); return;
    case VK_HOME: snprintf(buf, (size_t)n, "Home"); return;
    case VK_INSERT: snprintf(buf, (size_t)n, "Insert"); return;
    case VK_DELETE: snprintf(buf, (size_t)n, "Delete"); return;
    case VK_APPS: snprintf(buf, (size_t)n, "Menu"); return;
    default: break;
    }
    UINT sc = MapVirtualKeyA((UINT)key, MAPVK_VK_TO_VSC);
    LONG lp = (LONG)(sc << 16);
    if (key == VK_LEFT || key == VK_RIGHT || key == VK_UP || key == VK_DOWN ||
        key == VK_PRIOR || key == VK_NEXT || key == VK_END || key == VK_HOME ||
        key == VK_INSERT || key == VK_DELETE || key == VK_RCONTROL || key == VK_RMENU)
        lp |= (1 << 24);
    if (!GetKeyNameTextA(lp, buf, n)) snprintf(buf, (size_t)n, "Key %d", key);
}
void ventana_inicia_captura_tecla(int accion) {
    g_captura_bind = (accion >= 0 && accion < PTA_BIND_N) ? accion : -1;
}
int ventana_capturando_tecla(void) { return g_captura_bind; }
void ventana_resetea_teclas(void) {
    g_binds[PTA_BIND_HOME] = VK_ESCAPE;
    g_binds[PTA_BIND_FN] = VK_F2;
    g_binds[PTA_BIND_POUND] = VK_RCONTROL;
    g_binds[PTA_BIND_EURO] = VK_END;
    g_captura_bind = -1;
}

static WPARAM resuelve_vk(WPARAM vk, LPARAM lp) {
    UINT sc = (UINT)((lp >> 16) & 0xFF);
    int ext = (int)((lp >> 24) & 1);
    if (vk == VK_SHIFT) return MapVirtualKeyW(sc, MAPVK_VSC_TO_VK_EX);
    if (vk == VK_CONTROL) return ext ? VK_RCONTROL : VK_LCONTROL;
    if (vk == VK_MENU) return ext ? VK_RMENU : VK_LMENU;
    return vk;
}

static int pta_special_key(WPARAM vk) {
    uint8_t m = 0;
    if (GetKeyState(VK_SHIFT) & 0x8000) m |= 1;
    if (GetKeyState(VK_RMENU) & 0x8000) m |= 2;
    if ((int)vk == g_binds[PTA_BIND_HOME]) { pta_kbd_push(PTA_KEY_HOME, m); return 1; }
    if ((int)vk == g_binds[PTA_BIND_FN]) { pta_kbd_push(PTA_KEY_FN, m); return 1; }
    if ((int)vk == g_binds[PTA_BIND_POUND]) { pta_kbd_push(0x00A3u, m); return 1; }
    if ((int)vk == g_binds[PTA_BIND_EURO]) { pta_kbd_push(0x20ACu, m); return 1; }
    switch (vk) {
    case VK_RETURN: pta_kbd_push(PTA_KEY_ENTER, m); break;
    case VK_BACK: pta_kbd_push(PTA_KEY_BACKSPACE, m); break;
    case VK_TAB: pta_kbd_push(PTA_KEY_TAB, m); break;
    case VK_UP: pta_kbd_push(PTA_KEY_UP, m); break;
    case VK_DOWN: pta_kbd_push(PTA_KEY_DOWN, m); break;
    case VK_LEFT: pta_kbd_push(PTA_KEY_LEFT, m); break;
    case VK_RIGHT: pta_kbd_push(PTA_KEY_RIGHT, m); break;
    case VK_HOME:
    case VK_ESCAPE:
    case VK_LWIN:
    case VK_RWIN:
        pta_kbd_push(PTA_KEY_HOME, m); break;
    case VK_LCONTROL:
        pta_kbd_push(PTA_KEY_CTRL, m); break;
    case VK_LMENU:
        pta_kbd_push(PTA_KEY_LALT, m); break;
    case VK_RMENU:
        pta_kbd_push(PTA_KEY_RALT, m); break;
    case VK_LSHIFT:
        pta_kbd_push(PTA_KEY_LSHIFT, m); break;
    case VK_RSHIFT:
        pta_kbd_push(PTA_KEY_RSHIFT, m); break;
    case VK_INSERT:
    case VK_DELETE:
    case VK_APPS:
    case VK_F2: case VK_F3: case VK_F4: case VK_F5:
    case VK_F6: case VK_F7: case VK_F8: case VK_F9: case VK_F12:
        pta_kbd_push(PTA_KEY_FN, m); break;
    case VK_CAPITAL:
        pta_kbd_push(PTA_KEY_CAPSLOCK, m); break;
    default: break;
    }
    return 0;
}

static int tecla_menu(WPARAM vk) {
    switch (vk) {
    case VK_TAB: return MT_TAB;
    case VK_LEFT: return MT_IZQ;
    case VK_RIGHT: return MT_DER;
    case VK_UP: return MT_ARRIBA;
    case VK_DOWN: return MT_ABAJO;
    case VK_HOME: return MT_INICIO;
    case VK_END: return MT_FIN;
    case VK_BACK: return MT_BORRAR;
    case VK_DELETE: return MT_SUPR;
    case VK_RETURN: return MT_ENTER;
    case VK_ESCAPE: return MT_ESC;
    case VK_CONTROL: return MT_CTRL;
    case VK_SHIFT: return MT_SHIFT;
    }
    return 0;
}

static void tecla(WPARAM vk, int pulsada) {
    // Only map non-typing keys to DS buttons so normal typing never triggers DS face buttons!
    (void)vk; (void)pulsada;
}

static void raton(LPARAM lp, int pulsado) {
    if (dst_w <= 0 || dst_h <= 0) return;
    int x, y;
    if (disposicion) {  // la táctil es su recuadro
        if (ov_w <= 0 || ov_h <= 0) return;
        x = ((short)LOWORD(lp) - ov_x) * 256 / ov_w;
        y = ((short)HIWORD(lp) - ov_y) * 192 / ov_h;
        if ((short)LOWORD(lp) < ov_x || (short)HIWORD(lp) < ov_y) x = -1;  // la división redondea hacia 0
    } else if (pantalla_completa) {  // la táctil es la mitad derecha
        x = ((short)LOWORD(lp) - dst_x) * 512 / dst_w - 256;
        y = ((short)HIWORD(lp) - dst_y) * 192 / dst_h;
    } else {
        x = ((short)LOWORD(lp) - dst_x) * 256 / dst_w;
        y = ((short)HIWORD(lp) - dst_y) * 384 / dst_h - 192;
    }
    if (pulsado && x >= 0 && x < 256 && y >= 0 && y < 192) {
        g_lapiz_x = x;
        g_lapiz_y = y;
        g_lapiz = 1;
    } else {
        g_lapiz = 0;
    }
}

static LRESULT CALLBACK proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CLOSE: case WM_DESTROY: ExitProcess(0);
    case WM_KEYDOWN: {
        WPARAM vk = resuelve_vk(wp, lp);
        int rep = (lp & (1L << 30)) != 0;
        if (vk == VK_F1) { if (!rep) { g_captura_bind = -1; menu_alterna(); } return 0; }
        if (menu_abierto()) {
            if (g_captura_bind >= 0) {
                if (!rep && vk != 0) {
                    g_binds[g_captura_bind] = (int)vk;
                    g_captura_bind = -1;
                }
                return 0;
            }
            if (tecla_menu(wp)) menu_tecla(tecla_menu(wp), 1);
            return 0;
        }
        if (vk == VK_F11) { if (!rep) aplica_modo_pantalla(modo_pantalla ? 0 : 1); return 0; }
        g_ignora_char = pta_special_key(vk);
        return 0;
    }
    case WM_CHAR:
        if (menu_abierto()) {
            if (g_captura_bind < 0 && wp >= 32) menu_caracter((unsigned)wp);
        } else if (g_ignora_char) {
            g_ignora_char = 0;
        } else if (wp >= 32) {
            pta_kbd_push((uint16_t)wp, 0);
        }
        return 0;
    case WM_MOUSEWHEEL:
        menu_rueda((float)GET_WHEEL_DELTA_WPARAM(wp) / WHEEL_DELTA);
        return 0;
    case WM_RBUTTONDOWN: menu_boton(1, 1); return 0;
    case WM_RBUTTONUP: menu_boton(1, 0); return 0;
    case WM_SIZE:
        EnterCriticalSection(&cs_gdi);
        calcula_destino();
        LeaveCriticalSection(&cs_gdi);
        SetEvent(ev_pintar);
        return 0;
    case WM_SYSKEYDOWN: {
        WPARAM vk = resuelve_vk(wp, lp);
        int rep = (lp & (1L << 30)) != 0;
        if (menu_abierto() && g_captura_bind >= 0) {
            if (!rep && vk != 0) {
                g_binds[g_captura_bind] = (int)vk;
                g_captura_bind = -1;
            }
            return 0;
        }
        if (vk == VK_F10) { if (!rep) repe_guarda(); return 0; }
        if (vk == VK_RETURN) { if (!rep) aplica_modo_pantalla(modo_pantalla ? 0 : 1); return 0; }  // Alt + Enter
        if (!menu_abierto()) pta_special_key(vk);
        return 0;
    }
    case WM_SYSCOMMAND:  // ALT abre el menú de la ventana, que para este hilo (el del juego) hasta la siguiente tecla
        if ((wp & 0xFFF0) == SC_KEYMENU) return 0;
        break;
    case WM_ERASEBKGND: return 1;
    case WM_KEYUP:
        if (tecla_menu(wp)) menu_tecla(tecla_menu(wp), 0);
        tecla(wp, 0);  // soltar también para el juego (pudo pulsarse antes de abrir el menú)
        return 0;
    case WM_LBUTTONDOWN:
        SetCapture(h);
        if (menu_abierto()) { menu_raton((short)LOWORD(lp), (short)HIWORD(lp)); menu_boton(0, 1); }
        else raton(lp, 1);
        return 0;
    case WM_MOUSEMOVE:
        if (menu_abierto()) menu_raton((short)LOWORD(lp), (short)HIWORD(lp));
        else if (wp & MK_LBUTTON) raton(lp, 1);
        return 0;
    case WM_LBUTTONUP: ReleaseCapture(); menu_boton(0, 0); raton(lp, 0); return 0;
    case WM_PAINT: {  // lo pinta hilo_pinta (aquí, en el hilo del juego, no se espera a nada)
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);
        EndPaint(h, &ps);
        SetEvent(ev_pintar);
        return 0;
    }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static int64_t reloj(void) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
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

// ---- OpenGL ----
static GLuint tex_juego, tex_cartel;
static int tex_w, tex_h, cartel_w, cartel_h;
static char cartel_texto[128];

// Subir la imagen con búferes de píxeles (PBO): glTexSubImage2D directo dejaba al pintor parado hasta que la tarjeta
// acababa con la imagen anterior (4-7 ms a escala 4 con el monitor a 240 Hz); si eso pasaba de un refresco, se perdía
// una imagen y los FPS bailaban (166-174 de 180 en pantalla completa). Así se copia y se sigue.
#define GL_PIXEL_UNPACK_BUFFER 0x88EC
#define GL_STREAM_DRAW 0x88E0
#define GL_WRITE_ONLY 0x88B9
typedef void(APIENTRY *PfnGenBuffers)(GLsizei, GLuint *);
typedef void(APIENTRY *PfnBindBuffer)(GLenum, GLuint);
typedef void(APIENTRY *PfnBufferData)(GLenum, ptrdiff_t, const void *, GLenum);
typedef void *(APIENTRY *PfnMapBuffer)(GLenum, GLenum);
typedef GLboolean(APIENTRY *PfnUnmapBuffer)(GLenum);
static PfnGenBuffers p_glGenBuffers;
static PfnBindBuffer p_glBindBuffer;
static PfnBufferData p_glBufferData;
static PfnMapBuffer p_glMapBuffer;
static PfnUnmapBuffer p_glUnmapBuffer;
static GLuint pbo[3];
static int gl_pbo;

typedef BOOL(WINAPI *PfnSwapInterval)(int);
static PfnSwapInterval p_wglSwapIntervalEXT;

static int gl_inicia(HDC dc) {
    PIXELFORMATDESCRIPTOR pfd = {sizeof pfd, 1, PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER,
                                 PFD_TYPE_RGBA, 32};
    int pf = ChoosePixelFormat(dc, &pfd);
    if (!pf || !SetPixelFormat(dc, pf, &pfd)) return 0;
    HGLRC rc = wglCreateContext(dc);
    if (!rc || !wglMakeCurrent(dc, rc)) return 0;
    p_wglSwapIntervalEXT = (PfnSwapInterval)(void *)wglGetProcAddress("wglSwapIntervalEXT");
    if (p_wglSwapIntervalEXT) p_wglSwapIntervalEXT(g_vsync);
    glGenTextures(1, &tex_juego);
    glGenTextures(1, &tex_cartel);
    p_glGenBuffers = (PfnGenBuffers)(void *)wglGetProcAddress("glGenBuffers");
    p_glBindBuffer = (PfnBindBuffer)(void *)wglGetProcAddress("glBindBuffer");
    p_glBufferData = (PfnBufferData)(void *)wglGetProcAddress("glBufferData");
    p_glMapBuffer = (PfnMapBuffer)(void *)wglGetProcAddress("glMapBuffer");
    p_glUnmapBuffer = (PfnUnmapBuffer)(void *)wglGetProcAddress("glUnmapBuffer");
    if (p_glGenBuffers && p_glBindBuffer && p_glBufferData && p_glMapBuffer && p_glUnmapBuffer && !getenv("MKDS_SIN_PBO")) {
        p_glGenBuffers(3, pbo);
        gl_pbo = 1;
    }
    return 1;
}

// el cartel de la repetición, dibujado con GDI en una textura (fondo magenta = transparente)
static void gl_prepara_cartel(const char *av) {
    if (!strcmp(av, cartel_texto)) return;
    snprintf(cartel_texto, sizeof cartel_texto, "%s", av);
    wchar_t txt[128];
    MultiByteToWideChar(CP_UTF8, 0, av, -1, txt, 128);
    int alto = 64;
    HDC mdc = CreateCompatibleDC(NULL);
    HFONT fuente = CreateFontW(alto * 6 / 10, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
    HGDIOBJ vf = SelectObject(mdc, fuente);
    SIZE tam;
    GetTextExtentPoint32W(mdc, txt, (int)wcslen(txt), &tam);
    cartel_w = tam.cx + alto;
    cartel_h = alto;
    BITMAPINFO bi = {{sizeof bi.bmiHeader, cartel_w, -cartel_h, 1, 32, BI_RGB}};
    uint32_t *px;
    HBITMAP bmp = CreateDIBSection(mdc, &bi, DIB_RGB_COLORS, (void **)&px, NULL, 0);
    HGDIOBJ vb = SelectObject(mdc, bmp);
    for (int i = 0; i < cartel_w * cartel_h; i++) px[i] = 0x00FF00FF;
    HBRUSH fondo = CreateSolidBrush(RGB(20, 20, 30));
    HPEN borde = CreatePen(PS_SOLID, 3, RGB(255, 200, 40));
    HGDIOBJ vfo = SelectObject(mdc, fondo), vp = SelectObject(mdc, borde);
    RoundRect(mdc, 1, 1, cartel_w - 1, cartel_h - 1, alto / 2, alto / 2);
    SetBkMode(mdc, TRANSPARENT);
    SetTextColor(mdc, RGB(255, 255, 255));
    RECT caja = {0, 0, cartel_w, cartel_h};
    DrawTextW(mdc, txt, -1, &caja, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    GdiFlush();
    for (int i = 0; i < cartel_w * cartel_h; i++)
        px[i] = (px[i] & 0xFFFFFF) == 0xFF00FF ? 0 : (px[i] | 0xFF000000);
    glBindTexture(GL_TEXTURE_2D, tex_cartel);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, cartel_w, cartel_h, 0, GL_BGRA_EXT, GL_UNSIGNED_BYTE, px);
    SelectObject(mdc, vfo); SelectObject(mdc, vp); SelectObject(mdc, vb); SelectObject(mdc, vf);
    DeleteObject(fondo); DeleteObject(borde); DeleteObject(bmp); DeleteObject(fuente);
    DeleteDC(mdc);
}

static void gl_rect(float x, float y, float w, float h, float u0, float v0, float u1, float v1) {
    glBegin(GL_QUADS);
    glTexCoord2f(u0, v0); glVertex2f(x, y);
    glTexCoord2f(u1, v0); glVertex2f(x + w, y);
    glTexCoord2f(u1, v1); glVertex2f(x + w, y + h);
    glTexCoord2f(u0, v1); glVertex2f(x, y + h);
    glEnd();
}

static void gl_pinta(HDC dc, int i, int subir) {
    RECT r;
    GetClientRect(ventana, &r);
    int e = video_escala(), iw = 256 * e, ih = 384 * e;
    const uint32_t *px = e > 1 ? marcos[i].hd : marcos[i].baja;
    glBindTexture(GL_TEXTURE_2D, tex_juego);
    if (tex_w != iw || tex_h != ih) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        GLint filtro = e > 1 ? GL_LINEAR : GL_NEAREST;  // con reescalado se reduce: suave; sin él, píxeles nítidos
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, filtro);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, filtro);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, iw, ih, 0, GL_BGRA_EXT, GL_UNSIGNED_BYTE, px);
        tex_w = iw; tex_h = ih;
    } else if (subir) {
        LARGE_INTEGER s0, s1, sf;
        QueryPerformanceCounter(&s0);
        void *m = NULL;
        if (gl_pbo) {
            static int ip;
            ip = (ip + 1) % 3;
            ptrdiff_t tam = (ptrdiff_t)iw * ih * 4;
            p_glBindBuffer(GL_PIXEL_UNPACK_BUFFER, pbo[ip]);
            p_glBufferData(GL_PIXEL_UNPACK_BUFFER, tam, NULL, GL_STREAM_DRAW);  // sin esperar a la anterior
            m = p_glMapBuffer(GL_PIXEL_UNPACK_BUFFER, GL_WRITE_ONLY);
            if (m) {
                memcpy(m, px, (size_t)tam);
                p_glUnmapBuffer(GL_PIXEL_UNPACK_BUFFER);
                glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, iw, ih, GL_BGRA_EXT, GL_UNSIGNED_BYTE, NULL);
            }
            p_glBindBuffer(GL_PIXEL_UNPACK_BUFFER, 0);
        }
        if (!m) glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, iw, ih, GL_BGRA_EXT, GL_UNSIGNED_BYTE, px);
        QueryPerformanceCounter(&s1);
        QueryPerformanceFrequency(&sf);
        double sm = (double)(s1.QuadPart - s0.QuadPart) * 1000.0 / (double)sf.QuadPart;
        g_subir_ms += sm;
        if (sm > g_subir_max) g_subir_max = sm;
    }
    glViewport(0, 0, r.right, r.bottom);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0, r.right, r.bottom, 0, -1, 1);
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_TEXTURE_2D);
    glDisable(GL_BLEND);
    glColor4f(1, 1, 1, 1);
    EnterCriticalSection(&cs_gdi);
    float x = (float)dst_x, y = (float)dst_y, w = (float)dst_w, h = (float)dst_h;
    float ox = (float)ov_x, oy = (float)ov_y, ow = (float)ov_w, oh = (float)ov_h;
    int lado = pantalla_completa, al_lado = disposicion;
    LeaveCriticalSection(&cs_gdi);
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
    const char *av = repe_aviso();
    if (av) {
        gl_prepara_cartel(av);
        float alto = h / (lado ? 9.0f : 14.0f);
        if (alto < 24) alto = 24;
        float ancho = alto * (float)cartel_w / (float)cartel_h;
        glEnable(GL_BLEND);
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
        glBindTexture(GL_TEXTURE_2D, tex_cartel);
        gl_rect(x + (w - ancho) / 2, y + alto / 3, ancho, alto, 0, 0, 1, 1);
    }
    menu_pinta(r.right, r.bottom, r.right, r.bottom);  // el menú de ajustes y el contador de FPS, si toca
    // pruebas: MKDS_CAPTURA_VENTANA=x.bmp guarda lo que se ve en la ventana (con el menú) a los 5 s y sale
    // (MKDS_CAPTURA_VENTANA_EN=n: en la imagen n en vez de la 300)
    static const char *captura = (const char *)1;
    static int pintadas, en = 300;
    if (captura == (const char *)1) {
        captura = getenv("MKDS_CAPTURA_VENTANA");
        if (getenv("MKDS_CAPTURA_VENTANA_EN")) en = atoi(getenv("MKDS_CAPTURA_VENTANA_EN"));
    }
    if (captura && ++pintadas == en) {
        int w = r.right, hh = r.bottom;
        uint32_t *px = malloc((size_t)w * hh * 4);
        glReadBuffer(GL_BACK);
        glReadPixels(0, 0, w, hh, GL_BGRA_EXT, GL_UNSIGNED_BYTE, px);  // de abajo arriba, como un BMP normal
        FILE *f = fopen(captura, "wb");
        if (f && px) {
            uint32_t tam = 54 + (uint32_t)w * hh * 4, off = 54, cab_tam = 40, planos_bits = 1 | (32 << 16);
            uint8_t cab[54] = {'B', 'M'};
            memcpy(cab + 2, &tam, 4); memcpy(cab + 10, &off, 4); memcpy(cab + 14, &cab_tam, 4);
            memcpy(cab + 18, &w, 4); memcpy(cab + 22, &hh, 4); memcpy(cab + 26, &planos_bits, 4);
            fwrite(cab, 1, 54, f);
            fwrite(px, 4, (size_t)w * hh, f);
            fclose(f);
        }
        ExitProcess(0);
    }
    SwapBuffers(dc);  // espera al refresco del monitor
}

static DWORD WINAPI hilo_pinta(LPVOID p) {
    (void)p;
    HDC dc = GetDC(ventana);
    int gl = !getenv("MKDS_GDI") && gl_inicia(dc);
    if (gl && !menu_inicia()) fprintf(stderr, "[window] failed to initialize settings menu\n");
    int subido = -1;
    int64_t ts_subido = 0;
    int vsync_aplicado = g_vsync;
    for (;;) {
        if (gl && vsync_aplicado != g_vsync) {
            vsync_aplicado = g_vsync;
            if (p_wglSwapIntervalEXT) p_wglSwapIntervalEXT(vsync_aplicado);
        }
        if (!gl) WaitForSingleObject(ev_pintar, INFINITE);
        int i = elige_marco();
        if (i < 0) { if (gl) Sleep(1); continue; }
        if (gl) {
            int nuevo = i != subido || marco_ts[i] != ts_subido;
            if (!nuevo && !menu_abierto()) { Sleep(1); continue; }
            int64_t p0 = reloj();
            gl_pinta(dc, i, nuevo);
            if (nuevo) {
                InterlockedIncrement(&enseñadas);
                // MKDS_MIDE: cuánto tarda en pintarse y cada cuánto sale una imagen nueva
                static int64_t antes;
                int64_t p1 = reloj();
                LARGE_INTEGER f;
                QueryPerformanceFrequency(&f);
                double ms = (double)(p1 - p0) * 1000.0 / (double)f.QuadPart;
                g_pinta_ms += ms; g_pinta_n++;
                if (ms > g_pinta_max) g_pinta_max = ms;
                if (antes) {
                    double hueco = (double)(p1 - antes) * 1000.0 / (double)f.QuadPart;
                    if (hueco > g_hueco_max) g_hueco_max = hueco;
                    if (hueco > 8.5) g_huecos_largos++;
                }
                antes = p1;
            }
            subido = i;
            ts_subido = marco_ts[i];
        } else {
            imagen = marcos[i].baja;
            imagen_hd = marcos[i].hd;
            EnterCriticalSection(&cs_gdi);
            dibuja_en(dc);
            LeaveCriticalSection(&cs_gdi);
        }
    }
}

void ventana_inicia(void) {
    InitializeCriticalSection(&cs_marcos);
    InitializeCriticalSection(&cs_gdi);
    ev_pintar = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (getenv("MKDS_OCULTO")) { oculto = 1; return; }
    WNDCLASSW wc = {0};
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandle(NULL);
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hIcon = (HICON)LoadImageW(NULL, L"icono.ico", IMAGE_ICON, 0, 0, LR_LOADFROMFILE | LR_DEFAULTSIZE);  // el logo
    wc.lpszClassName = L"mkds";
    RegisterClassW(&wc);
    const char *env;
    if ((env = getenv("PTA_SCREEN_LAYOUT")) || (env = getenv("MKDS_DISPOSICION"))) disposicion = atoi(env);
    if (disposicion < 0 || disposicion > 2) disposicion = 1;
    if ((env = getenv("PTA_INTEGER_SCALING")) || (env = getenv("MKDS_ESCALA_ENTERA"))) escala_entera = atoi(env) != 0;
    if ((env = getenv("PTA_VSYNC")) || (env = getenv("MKDS_VSYNC"))) g_vsync = atoi(env) != 0;
    RECT r = {0, 0, ancho_ventana(), 384 * ESCALA};
    DWORD estilo = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&r, estilo, FALSE);
    int fuera = getenv("MKDS_VENTANA_FUERA") != NULL;  // pruebas: la ventana fuera de la pantalla, sin molestar
    ventana = CreateWindowExW(fuera ? WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE : 0, L"mkds", L"Pokemon Typing Adventure Recompiled", estilo,
                              fuera ? -6000 : CW_USEDEFAULT, fuera ? -6000 : CW_USEDEFAULT,
                              r.right - r.left, r.bottom - r.top, NULL, NULL, wc.hInstance, NULL);
    bmi.bmiHeader.biSize = sizeof bmi.bmiHeader;
    bmi.bmiHeader.biWidth = 256;
    bmi.bmiHeader.biHeight = -384;  // de arriba abajo
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    bmi_lado = bmi;
    bmi_lado.bmiHeader.biWidth = 512;
    bmi_lado.bmiHeader.biHeight = -192;
    int e = video_escala();
    bmi_hd = bmi;
    bmi_hd.bmiHeader.biWidth = 256 * e;
    bmi_hd.bmiHeader.biHeight = -384 * e;
    bmi_lado_hd = bmi;
    bmi_lado_hd.bmiHeader.biWidth = 512 * e;
    bmi_lado_hd.bmiHeader.biHeight = -192 * e;
    bmi_una = bmi;
    bmi_una.bmiHeader.biHeight = -192;
    bmi_una_hd = bmi_hd;
    bmi_una_hd.bmiHeader.biHeight = -192 * e;
    ShowWindow(ventana, fuera ? SW_SHOWNOACTIVATE : SW_SHOW);
    int modo_ini = 0;
    if ((env = getenv("PTA_DISPLAY_MODE")) || (env = getenv("MKDS_MODO_PANTALLA"))) modo_ini = atoi(env);
    else if (getenv("MKDS_PANTALLA_COMPLETA") && atoi(getenv("MKDS_PANTALLA_COMPLETA"))) modo_ini = 1;
    if (modo_ini) aplica_modo_pantalla(modo_ini);
    CreateThread(NULL, 0, hilo_mando_ps, NULL, 0, NULL);
    HANDLE h = CreateThread(NULL, 0, hilo_pinta, NULL, 0, NULL);
    SetThreadPriority(h, THREAD_PRIORITY_ABOVE_NORMAL);  // casi todo lo que hace es esperar: que no pierda refrescos
    CloseHandle(h);
}

// MKDS_GRABA=portada.mp4 (tools/graba_portada.sh): graba el vídeo de la portada del launcher con el modo
// demostración del título. Detecta solas las carreras (hay 3D en pantalla) y de cada una guarda 15 s de la
// pantalla de arriba (desde el segundo 5, tras la salida) mandándolos a ffmpeg; tras MKDS_GRABA_CARRERAS
// carreras (7) cierra el vídeo y termina.
#include "gpu3d.h"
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
        ff = _popen(orden, "wb");
    }
    if (!ff) return;
    if (gx_polis() <= 50) { fuera++; return; }  // sin carrera (título, fundidos)
    if (fuera >= 120) { carrera++; fotogramas = 0; }  // 2 s sin 3D: es otra carrera
    fuera = 0;
    fotogramas++;
    if (fotogramas > 300 && fotogramas <= 300 + 900)
        fwrite(e > 1 ? hd : baja, 4, (size_t)256 * e * 192 * e, ff);  // la pantalla de arriba va primero
    if (carrera >= carreras_max && fotogramas == 300 + 900) {
        _pclose(ff);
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
    SetEvent(ev_pintar);
}

// imágenes intermedias (video.c): se rellena la imagen (a tamaño grande si hay reescalado) y se publica con
// la hora a la que toca enseñarla
uint32_t *ventana_reserva_intermedia(void) {
    Marco *m = reserva();
    return video_escala() > 1 ? m->hd : m->baja;
}
void ventana_publica_intermedia(int64_t ts) {
    guarda_intermedia();  // pruebas (MKDS_CAPTURA_TODO): también con ventana
    if (oculto) return;
    publica(ts);
}

int64_t ventana_reloj(void) { return reloj(); }

void ventana_muestra(const uint32_t *arriba, const uint32_t *abajo) { ventana_muestra_en(arriba, abajo, 0); }

// una imagen del juego; ts = cuándo enseñarla (0 = ya)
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

// ---- mando de PlayStation (DualSense / DualShock 4) por HID --------------------
static volatile uint16_t ps_in = 0x3FF, ps_xy = 3;
static volatile int ps_combo, ps_producto;  // L3 + R3 pulsados; qué mando de PS está conectado

static HANDLE abre_mando_ps(void) {
    GUID guid;
    HidD_GetHidGuid(&guid);
    HDEVINFO lista = SetupDiGetClassDevsW(&guid, NULL, NULL, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (lista == INVALID_HANDLE_VALUE) return NULL;
    HANDLE res = NULL;
    SP_DEVICE_INTERFACE_DATA ifd = {sizeof ifd};
    for (DWORD i = 0; !res && SetupDiEnumDeviceInterfaces(lista, NULL, &guid, i, &ifd); i++) {
        DWORD tam = 0;
        SetupDiGetDeviceInterfaceDetailW(lista, &ifd, NULL, 0, &tam, NULL);
        SP_DEVICE_INTERFACE_DETAIL_DATA_W *det = malloc(tam);
        if (!det) continue;
        det->cbSize = sizeof *det;
        if (SetupDiGetDeviceInterfaceDetailW(lista, &ifd, det, tam, NULL, NULL)) {
            HANDLE h = CreateFileW(det->DevicePath, GENERIC_READ | GENERIC_WRITE,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
            if (h != INVALID_HANDLE_VALUE) {
                HIDD_ATTRIBUTES at = {sizeof at};
                if (HidD_GetAttributes(h, &at) && at.VendorID == 0x054C &&
                    (at.ProductID == 0x0CE6 || at.ProductID == 0x0DF2 ||   // DualSense / Edge
                     at.ProductID == 0x05C4 || at.ProductID == 0x09CC))    // DualShock 4
                    res = h;
                else
                    CloseHandle(h);
            }
        }
        free(det);
    }
    SetupDiDestroyDeviceInfoList(lista);
    return res;
}

// sticks, botones de caras + cruceta (b0), hombros (b1)
static void interpreta_ps(uint8_t lx, uint8_t ly, uint8_t b0, uint8_t b1) {
    uint16_t in = 0x3FF, xy = 3;
    int hat = b0 & 15;
    int arriba = hat == 7 || hat == 0 || hat == 1 || ly < 64;
    int derecha = hat == 1 || hat == 2 || hat == 3 || lx > 192;
    int abajo = hat == 3 || hat == 4 || hat == 5 || ly > 192;
    int izquierda = hat == 5 || hat == 6 || hat == 7 || lx < 64;
    unsigned f = 0;                   // botones por posición (menu.h), a los de la DS en mando_botones
    if (b0 & 0x20) f |= 1u << MF_ABAJO;      // cruz
    if (b0 & 0x40) f |= 1u << MF_DERECHA;    // círculo
    if (b0 & 0x10) f |= 1u << MF_IZQUIERDA;  // cuadrado
    if (b0 & 0x80) f |= 1u << MF_ARRIBA;     // triángulo
    if (b1 & 0x01) f |= 1u << MF_LB;         // L1
    if (b1 & 0x02) f |= 1u << MF_RB;         // R1
    if (b1 & 0x04) f |= 1u << MF_LT;         // L2
    if (b1 & 0x08) f |= 1u << MF_RT;         // R2
    if (b1 & 0x10) f |= 1u << MF_SELECT;     // Create
    if (b1 & 0x20) f |= 1u << MF_START;      // Options
    if (derecha) in &= ~0x10;
    if (izquierda) in &= ~0x20;
    if (arriba) in &= ~0x40;
    if (abajo) in &= ~0x80;
    mando_botones(f, &in, &xy);
    ps_in = in;
    ps_xy = xy;
    ps_combo = (b1 & 0xC0) == 0xC0;   // L3 + R3: menú de ajustes
}

static DWORD WINAPI hilo_mando_ps(LPVOID p) {
    (void)p;
    for (;;) {
        HANDLE h = abre_mando_ps();
        if (!h) { Sleep(2000); continue; }
        HIDD_ATTRIBUTES at = {sizeof at};
        ps_producto = HidD_GetAttributes(h, &at) ? at.ProductID : 1;
        // el DualShock 4 por USB también manda el informe 0x01 de 64 bytes, pero con los botones en [5] y [6]
        // (en [8] y [9] van L2 y R2): leído como un DualSense, la cruceta se quedaba "arriba" (issue #25)
        int ds4 = ps_producto == 0x05C4 || ps_producto == 0x09CC;
        uint8_t buf[128];
        DWORD n;
        while (ReadFile(h, buf, sizeof buf, &n, NULL)) {
            if (buf[0] == 0x31 && n >= 12) {            // DualSense por Bluetooth (informe completo)
                interpreta_ps(buf[2], buf[3], buf[9], buf[10]);
            } else if (buf[0] == 0x01 && n >= 40 && !ds4) {  // DualSense por USB
                interpreta_ps(buf[1], buf[2], buf[8], buf[9]);
            } else if (buf[0] == 0x01 && n >= 9) {      // DualShock 4 (USB o Bluetooth), o informe simple por Bluetooth
                interpreta_ps(buf[1], buf[2], buf[5], buf[6]);
            } else if (buf[0] == 0x11 && n >= 12) {     // DualShock 4 por Bluetooth
                interpreta_ps(buf[3], buf[4], buf[7], buf[8]);
            }
        }
        CloseHandle(h);  // desconectado: esperar a que vuelva
        ps_in = 0x3FF;
        ps_xy = 3;
        ps_combo = ps_producto = 0;
    }
}

// Mando: se suma a lo que se pulse en el teclado
static void lee_mando(uint16_t *in, uint16_t *xy, int *combo) {
    *in = 0x3FF;
    *xy = 3;
    *combo = 0;
    XINPUT_STATE st;
    for (DWORD i = 0; i < 4; i++) {
        if (XInputGetState(i, &st) != ERROR_SUCCESS) continue;
        WORD b = st.Gamepad.wButtons;
        SHORT lx = st.Gamepad.sThumbLX, ly = st.Gamepad.sThumbLY;
        const SHORT zona = 12000;
        struct { int pulsado, bit; } m[] = {  // la cruceta
            {(b & XINPUT_GAMEPAD_DPAD_RIGHT) || lx > zona, 4}, {(b & XINPUT_GAMEPAD_DPAD_LEFT) || lx < -zona, 5},
            {(b & XINPUT_GAMEPAD_DPAD_UP) || ly > zona, 6}, {(b & XINPUT_GAMEPAD_DPAD_DOWN) || ly < -zona, 7},
        };
        for (int k = 0; k < 4; k++)
            if (m[k].pulsado) *in &= (uint16_t)~(1u << m[k].bit);
        struct { int pulsado, fisico; } f[] = {  // los botones, por posición (menu.h)
            {b & XINPUT_GAMEPAD_A, MF_ABAJO}, {b & XINPUT_GAMEPAD_B, MF_DERECHA}, {b & XINPUT_GAMEPAD_X, MF_IZQUIERDA},
            {b & XINPUT_GAMEPAD_Y, MF_ARRIBA}, {b & XINPUT_GAMEPAD_LEFT_SHOULDER, MF_LB},
            {b & XINPUT_GAMEPAD_RIGHT_SHOULDER, MF_RB}, {st.Gamepad.bLeftTrigger > 60, MF_LT},
            {st.Gamepad.bRightTrigger > 60, MF_RT}, {b & XINPUT_GAMEPAD_BACK, MF_SELECT},
            {b & XINPUT_GAMEPAD_START, MF_START},
        };
        unsigned fis = 0;
        for (int k = 0; k < MF_N; k++)
            if (f[k].pulsado) fis |= 1u << f[k].fisico;
        mando_botones(fis, in, xy);
        if ((b & XINPUT_GAMEPAD_LEFT_THUMB) && (b & XINPUT_GAMEPAD_RIGHT_THUMB)) *combo = 1;
    }
}

// Botones que pulsa el guion de pruebas (MKDS_GUION, en ds.c): se suman al teclado y al mando
volatile uint16_t g_guion_in = 0x3FF, g_guion_xy = 3;

// los mandos conectados (para el menú)
int ventana_mandos(char nombres[][64], int max) {
    int n = 0;
    XINPUT_STATE st;
    for (DWORD i = 0; i < 4 && n < max; i++)
        if (XInputGetState(i, &st) == ERROR_SUCCESS) snprintf(nombres[n++], 64, "Xbox / XInput %lu", i + 1);
    int p = ps_producto;
    if (p && n < max)
        snprintf(nombres[n++], 64, "%s", p == 0x05C4 || p == 0x09CC ? "DualShock 4" : p == 0x0DF2 ? "DualSense Edge" : "DualSense");
    return n;
}

void ventana_mensajes(void) {
    uint16_t mando_in = 0x3FF, mando_xy = 3;
    int combo = 0;
    if (!oculto) {
        MSG m;
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        lee_mando(&mando_in, &mando_xy, &combo);
    }
    static int combo_antes;  // L3 + R3: abre o cierra el menú
    combo |= ps_combo;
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
        if (pide_entera != escala_entera) {
            escala_entera = pide_entera;
            EnterCriticalSection(&cs_gdi);
            calcula_destino();
            LeaveCriticalSection(&cs_gdi);
            SetEvent(ev_pintar);
        }
        pide_entera = -1;
    }
    if (menu_abierto()) {  // el menú se queda los botones; el juego no ve nada pulsado
        menu_mando(mando_in & ps_in);
        g_keyinput = g_guion_in;
        g_keyxy = g_guion_xy;
        g_lapiz = 0;
        return;
    }
    g_keyinput = teclado_in & mando_in & ps_in & g_guion_in;
    g_keyxy = (uint16_t)(teclado_xy & mando_xy & ps_xy & g_guion_xy);
}

// Para guardar una captura (MKDS_CAPTURA=archivo.bmp)
void ventana_guarda_bmp(const char *ruta) {
    FILE *f = fopen(ruta, "wb");
    if (!f) return;
    int e = video_escala();  // con reescalado, a tamaño grande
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
    fwrite(e > 1 ? ultimo->hd : ultimo->baja, 4, (size_t)256 * 384 * e * e, f);
    fclose(f);
}

void ventana_guarda_bmp_de(const char *ruta, const uint32_t *px, int e) {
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

// Contador de FPS en el título de la ventana
void ventana_titulo_fps(int fps, int fps3d) {
    int pantalla = (int)InterlockedExchange(&enseñadas, 0);
    menu_pon_fps(fps, fps3d, pantalla);
    if (oculto || !ventana) return;
    if (getenv("MKDS_MIDE")) {
        extern volatile double g_monta_ms, g_inter_ms, g_monta_max;
        extern volatile int g_monta_n, g_fotos_saltadas;
        fprintf(stderr, "      [ritmo] juego %d, 3D %d, en pantalla %d | montaje: 2D %.2f ms + intermedias y copias %.2f ms, máx %.2f, saltadas %d "
                "| subir %.2f ms, máx %.2f | pintar: %.2f ms, máx %.2f | hueco máx %.2f ms, huecos > 8,5 ms: %d\n", fps, fps3d, pantalla,
                g_monta_n ? g_monta_ms / g_monta_n : 0, g_monta_n ? g_inter_ms / g_monta_n : 0, g_monta_max, g_fotos_saltadas,
                g_pinta_n ? g_subir_ms / g_pinta_n : 0, g_subir_max,
                g_pinta_n ? g_pinta_ms / g_pinta_n : 0, g_pinta_max, g_hueco_max, g_huecos_largos);
        g_monta_ms = g_inter_ms = g_monta_max = 0; g_monta_n = g_fotos_saltadas = 0;
        g_pinta_ms = g_pinta_max = g_hueco_max = g_subir_ms = g_subir_max = 0; g_pinta_n = g_huecos_largos = 0;
    }
    wchar_t t[128];
    const char *av = repe_aviso();
    wchar_t avw[128];
    if (av) MultiByteToWideChar(CP_UTF8, 0, av, -1, avw, 128);
    if (av) swprintf(t, 128, L"Pokemon Typing Adventure Recompiled  -  %ls", avw);
    else swprintf(t, 128, L"Pokemon Typing Adventure Recompiled  -  %d FPS", fps);
    SetWindowTextW(ventana, t);
}
