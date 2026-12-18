// In-game Settings Menu (F1) for Pokemon Typing Adventure Recompiled, built with Dear ImGui.
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <time.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "imgui/imgui.h"
#include "imgui/imgui_impl_opengl2.h"
#include "menu.h"

extern "C" {
void gx_pon_fps(int fps);
void gx_pon_gpu(int si);
void gx_pon_suavizado(int si);
int gx_polis(void);
void sonido_pon_volumen(int volumen, int silencio);
void mic_pon(int activo, int ganancia);
}

#ifdef _WIN32
static CRITICAL_SECTION g_cs;
static void lock_q(void) { EnterCriticalSection(&g_cs); }
static void unlock_q(void) { LeaveCriticalSection(&g_cs); }
static void init_q(void) { InitializeCriticalSection(&g_cs); }
#else
static pthread_mutex_t g_cs = PTHREAD_MUTEX_INITIALIZER;
static void lock_q(void) { pthread_mutex_lock(&g_cs); }
static void unlock_q(void) { pthread_mutex_unlock(&g_cs); }
static void init_q(void) {}
#endif

enum { EV_KEY, EV_CHAR, EV_MOUSE, EV_BTN, EV_WHEEL };
struct Event { int type, a, b; float x, y; };
static Event g_q[512];
static int g_qn;
static volatile int g_open, g_ready;
static volatile int g_fps_game, g_fps_3d, g_fps_screen;

static void push_ev(Event e) {
    if (!g_ready || !g_open) return;
    lock_q();
    if (g_qn < 512) g_q[g_qn++] = e;
    unlock_q();
}

extern "C" int menu_abierto(void) { return g_ready && g_open; }
extern "C" void menu_tecla(int t, int p) { Event e = {EV_KEY, t, p, 0, 0}; push_ev(e); }
extern "C" void menu_caracter(unsigned c) { Event e = {EV_CHAR, (int)c, 0, 0, 0}; push_ev(e); }
extern "C" void menu_raton(float x, float y) { Event e = {EV_MOUSE, 0, 0, x, y}; push_ev(e); }
extern "C" void menu_boton(int b, int p) { Event e = {EV_BTN, b, p, 0, 0}; push_ev(e); }
extern "C" void menu_rueda(float dy) { Event e = {EV_WHEEL, 0, 0, 0, dy}; push_ev(e); }
extern "C" void menu_pon_fps(int j, int t, int p) { g_fps_game = j; g_fps_3d = t; g_fps_screen = p; }
extern "C" void menu_mando(unsigned short in) { (void)in; }

extern "C" void mando_botones(unsigned fisicos, unsigned short *in, unsigned short *xy) {
    static const int map_in[MF_N] = {0, 1, -1, -1, 9, 8, 9, 8, 2, 3};
    for (int f = 0; f < MF_N; f++) {
        if (!(fisicos & (1u << f))) continue;
        if (map_in[f] >= 0) *in &= (unsigned short)~(1u << map_in[f]);
        else if (f == MF_IZQUIERDA) *xy &= (unsigned short)~2u;
        else if (f == MF_ARRIBA) *xy &= (unsigned short)~1u;
    }
}

static struct {
    int show_fps;
    int volume;
    int mute;
    int gpu;
    int antialias;
} g_cfg = {0, 100, 0, 0, 1};

static void save_settings(void) {
    FILE *f = fopen("settings.ini", "w");
    if (!f) return;
    fprintf(f,
            "SHOW_FPS=%d\nVOLUME=%d\nMUTE=%d\nDISPLAY_MODE=%d\nVSYNC=%d\nSCREEN_LAYOUT=%d\n"
            "INTEGER_SCALING=%d\nVOICE_MODE=%d\nGPU=%d\nANTIALIAS=%d\n"
            "KEY_HOME=%d\nKEY_FN=%d\nKEY_POUND=%d\nKEY_EURO=%d\n",
            g_cfg.show_fps, g_cfg.volume, g_cfg.mute, ventana_modo_pantalla(), ventana_vsync(),
            ventana_disposicion(), ventana_escala_entera(), pta_voz_modo(), g_cfg.gpu, g_cfg.antialias,
            ventana_tecla_bind(PTA_BIND_HOME), ventana_tecla_bind(PTA_BIND_FN),
            ventana_tecla_bind(PTA_BIND_POUND), ventana_tecla_bind(PTA_BIND_EURO));
    fclose(f);
}

extern "C" void menu_alterna(void) {
    if (!g_ready) return;
    g_open = !g_open;
    if (!g_open) {
        ventana_inicia_captura_tecla(-1);
        save_settings();
    }
}

static double now_s(void) {
#ifdef _WIN32
    static LARGE_INTEGER f;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)f.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
#endif
}

static ImGuiKey to_imgui_key(int t) {
    switch (t) {
    case MT_TAB: return ImGuiKey_Tab;
    case MT_IZQ: return ImGuiKey_LeftArrow;
    case MT_DER: return ImGuiKey_RightArrow;
    case MT_ARRIBA: return ImGuiKey_UpArrow;
    case MT_ABAJO: return ImGuiKey_DownArrow;
    case MT_INICIO: return ImGuiKey_Home;
    case MT_FIN: return ImGuiKey_End;
    case MT_BORRAR: return ImGuiKey_Backspace;
    case MT_SUPR: return ImGuiKey_Delete;
    case MT_ENTER: return ImGuiKey_Enter;
    case MT_ESC: return ImGuiKey_Escape;
    default: return ImGuiKey_None;
    }
}

extern "C" int menu_inicia(void) {
    init_q();
    const char *e;
    if ((e = getenv("PTA_SHOW_FPS")) || (e = getenv("MKDS_MOSTRAR_FPS"))) g_cfg.show_fps = atoi(e);
    if ((e = getenv("PTA_VOLUME")) || (e = getenv("MKDS_VOLUMEN"))) g_cfg.volume = atoi(e);
    if ((e = getenv("PTA_MUTE")) || (e = getenv("MKDS_SILENCIO"))) g_cfg.mute = atoi(e);
    if ((e = getenv("PTA_GPU")) || (e = getenv("MKDS_GPU"))) g_cfg.gpu = atoi(e);
    if ((e = getenv("PTA_ANTIALIAS")) || (e = getenv("MKDS_SUAVIZADO"))) g_cfg.antialias = atoi(e);
    if ((e = getenv("PTA_VOICE_MODE")) || (e = getenv("MKDS_VOCES"))) pta_pon_voz_modo(atoi(e));
    if ((e = getenv("PTA_KEY_HOME")) || (e = getenv("MKDS_TECLA_HOME"))) ventana_pon_tecla_bind(PTA_BIND_HOME, atoi(e));
    if ((e = getenv("PTA_KEY_FN")) || (e = getenv("MKDS_TECLA_FN"))) ventana_pon_tecla_bind(PTA_BIND_FN, atoi(e));
    if ((e = getenv("PTA_KEY_POUND")) || (e = getenv("MKDS_TECLA_POUND"))) ventana_pon_tecla_bind(PTA_BIND_POUND, atoi(e));
    if ((e = getenv("PTA_KEY_EURO")) || (e = getenv("MKDS_TECLA_EURO"))) ventana_pon_tecla_bind(PTA_BIND_EURO, atoi(e));
    sonido_pon_volumen(g_cfg.volume, g_cfg.mute);
    gx_pon_gpu(g_cfg.gpu);
    gx_pon_suavizado(g_cfg.antialias);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = NULL;
    ImGui::StyleColorsDark();
    if (!ImGui_ImplOpenGL2_Init()) return 0;
    g_ready = 1;
    return 1;
}

extern "C" void menu_pinta(int w, int h, int px_w, int px_h) {
    if (!g_ready || w <= 0 || h <= 0) return;
    if (!g_open && !g_cfg.show_fps) return;

    ImGuiIO &io = ImGui::GetIO();
    static double prev_t;
    double cur_t = now_s();
    io.DeltaTime = (prev_t > 0 && cur_t > prev_t) ? (float)(cur_t - prev_t) : (1.0f / 60.0f);
    prev_t = cur_t;
    io.DisplaySize = ImVec2((float)w, (float)h);
    io.DisplayFramebufferScale = ImVec2((float)px_w / w, (float)px_h / h);

    Event local[512];
    int n = 0;
    lock_q();
    n = g_qn;
    if (n > 0) memcpy(local, g_q, (size_t)n * sizeof(Event));
    g_qn = 0;
    unlock_q();
    for (int i = 0; i < n; i++) {
        Event &e = local[i];
        if (e.type == EV_KEY) {
            if (e.a == MT_ESC && e.b) { menu_alterna(); continue; }
            ImGuiKey k = to_imgui_key(e.a);
            if (k != ImGuiKey_None) io.AddKeyEvent(k, e.b != 0);
        } else if (e.type == EV_CHAR) {
            io.AddInputCharacter((unsigned int)e.a);
        } else if (e.type == EV_MOUSE) {
            io.AddMousePosEvent(e.x, e.y);
        } else if (e.type == EV_BTN) {
            io.AddMouseButtonEvent(e.a, e.b != 0);
        } else if (e.type == EV_WHEEL) {
            io.AddMouseWheelEvent(0.0f, e.y);
        }
    }

    ImGui_ImplOpenGL2_NewFrame();
    ImGui::NewFrame();

    if (g_cfg.show_fps) {
        ImGui::SetNextWindowPos(ImVec2((float)w - 12.0f, 12.0f), ImGuiCond_Always, ImVec2(1, 0));
        ImGui::SetNextWindowBgAlpha(0.6f);
        ImGui::Begin("##fps", NULL, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings);
        ImGui::Text("%d FPS", g_fps_screen);
        ImGui::End();
    }

    if (g_open) {
        ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(5, 8, 16, 165));
        ImGui::SetNextWindowPos(ImVec2(w * 0.5f, h * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(500, 495), ImGuiCond_Always);
        ImGui::Begin("Pokemon Typing Adventure Recompiled - Settings", NULL,
                     ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);

        if (ImGui::BeginTabBar("SettingsTabs")) {
            if (ImGui::BeginTabItem("General")) {
                ImGui::Spacing();
                int dmode = ventana_modo_pantalla();
                const char *dmodes[] = {"Windowed", "Borderless Windowed", "Fullscreen"};
                if (ImGui::Combo("Display Mode (F11)", &dmode, dmodes, 3)) ventana_pon_modo_pantalla(dmode);

                bool vsync = ventana_vsync() != 0;
                if (ImGui::Checkbox("V-Sync", &vsync)) ventana_pon_vsync(vsync ? 1 : 0);

                bool integer_scale = ventana_escala_entera() != 0;
                if (ImGui::Checkbox("Integer Scaling (Pixel-Perfect)", &integer_scale))
                    ventana_pon_escala_entera(integer_scale ? 1 : 0);

                int disp = ventana_disposicion();
                const char *layouts[] = {"Stacked (Top / Bottom)", "Side-by-Side (16:9)", "Picture-in-Picture"};
                if (ImGui::Combo("Screen Layout", &disp, layouts, 3)) ventana_pon_disposicion(disp);

                bool show_fps = g_cfg.show_fps != 0;
                if (ImGui::Checkbox("Show FPS Counter", &show_fps)) g_cfg.show_fps = show_fps ? 1 : 0;

                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();
                if (ImGui::SliderInt("Audio Volume", &g_cfg.volume, 0, 100)) sonido_pon_volumen(g_cfg.volume, g_cfg.mute);
                bool mute = g_cfg.mute != 0;
                if (ImGui::Checkbox("Mute Audio", &mute)) { g_cfg.mute = mute ? 1 : 0; sonido_pon_volumen(g_cfg.volume, g_cfg.mute); }

                int vmode = pta_voz_modo();
                const char *vmodes[] = {"Full Voice Acting", "Names & Letters Only", "No Voice Acting"};
                if (ImGui::Combo("Voice Acting", &vmode, vmodes, 3)) pta_pon_voz_modo(vmode);

                ImGui::Spacing();
                ImGui::Separator();
                ImGui::TextDisabled("Universal PC Keyboard active (any keyboard layout supported).");
                ImGui::EndTabItem();
            }

            if (ImGui::BeginTabItem("Controls")) {
                ImGui::Spacing();
                ImGui::Text("Custom Special Keybinds (click to rebind):");
                ImGui::Spacing();

                int cap = ventana_capturando_tecla();
                static const char *bind_labels[PTA_BIND_N] = {"DS HOME Key", "DS Fn Key", "Pound (GBP)", "Euro (EUR)"};
                for (int b = 0; b < PTA_BIND_N; b++) {
                    char key_name[64];
                    if (cap == b) {
                        snprintf(key_name, sizeof key_name, "Press any key...###bind%d", b);
                    } else {
                        char kn[48];
                        ventana_nombre_tecla(ventana_tecla_bind(b), kn, (int)sizeof kn);
                        snprintf(key_name, sizeof key_name, "%s###bind%d", kn, b);
                    }
                    ImGui::AlignTextToFramePadding();
                    ImGui::Text("%-14s", bind_labels[b]);
                    ImGui::SameLine(145.0f);
                    if (ImGui::Button(key_name, ImVec2(175, 0))) {
                        ventana_inicia_captura_tecla(cap == b ? -1 : b);
                    }
                    if (cap == b) {
                        ImGui::SameLine();
                        if (ImGui::Button("Cancel")) ventana_inicia_captura_tecla(-1);
                    }
                }
                ImGui::Spacing();
                if (ImGui::Button("Reset Defaults")) ventana_resetea_teclas();

                ImGui::Spacing();
                ImGui::Separator();
                ImGui::Spacing();
                ImGui::Text("Built-In Controls Reference:");
                ImGui::Spacing();
                if (ImGui::BeginTable("CtrlRef", 2, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg)) {
                    ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthFixed, 175.0f);
                    ImGui::TableSetupColumn("PC Input", ImGuiTableColumnFlags_WidthStretch);
                    struct { const char *a, *k; } rows[] = {
                        {"Typing (Letters / Symbols)", "Any PC keyboard layout"},
                        {"DS HOME Key", "Custom bind, Home, Esc, Super/Win"},
                        {"DS Fn Key", "Custom bind, F2-F9, F12, Del, Ins, Menu"},
                        {"Left / Right Shift", "Left Shift / Right Shift"},
                        {"Control / Alt / AltGr", "Left Ctrl / Left Alt / Right Alt"},
                        {"Pound / Euro", "Custom binds (defaults: Right Ctrl / End)"},
                        {"Navigation & Editing", "Arrows, Enter, Backspace, Tab, Caps"},
                        {"DS Touch Screen", "Left-click / drag on bottom screen"},
                        {"Settings / Fullscreen", "F1 (Settings) / F11 or Alt+Enter"},
                    };
                    for (int r = 0; r < (int)(sizeof rows / sizeof rows[0]); r++) {
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(rows[r].a);
                        ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(rows[r].k);
                    }
                    ImGui::EndTable();
                }
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }

        ImGui::SetCursorPosY(455.0f);
        ImGui::Separator();
        ImGui::Spacing();
        if (ImGui::Button("Resume Game (F1)", ImVec2(236, 0))) menu_alterna();
        ImGui::SameLine();
        if (ImGui::Button("Quit Game", ImVec2(236, 0))) {
            save_settings();
            exit(0);
        }

        ImGui::End();
    }

    ImGui::Render();
    ImGui_ImplOpenGL2_RenderDrawData(ImGui::GetDrawData());
}
