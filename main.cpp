#include <mod/amlmod.h>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <sys/stat.h>
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include "stb_image.h"

MYMOD(net.custom.bullettime, BulletTime, 1.0, Me)

struct CRect { float x1, y1, x2, y2; };
struct CRGBA { uint8_t r, g, b, a; };
struct RwImage { int flags, width, height, depth, stride; uint8_t* pixels; void* palette; };
struct RsGlobalT { const char* name; int width, height; };

static void (*DrawRect)(const CRect&, const CRGBA&);
static void (*DrawSprite)(void**, const CRect&, const CRGBA&);
static RwImage* (*ImageCreate)(int, int, int);
static RwImage* (*ImageAlloc)(RwImage*);
static int (*ImageDestroy)(RwImage*);
static RwImage* (*FindFormat)(RwImage*, int, int*, int*, int*, int*);
static void* (*RasterCreate)(int, int, int, int);
static void* (*RasterSetFromImage)(void*, RwImage*);
static void* (*TextureCreate)(void*);
static void* (*FindPlayerPed)(int);
static float* timeScale;
static RsGlobalT* screen;

// Settings (screen = 640 x 448)
static float btnX = 320, btnY = 42, btnSize = 44, barX = 456, barY = 98, barW = 100, barH = 5;
static float speed = 0.3f, seconds = 8;

static const char* BASES[] = {
    "/storage/emulated/0/Android_unprotected/data/com.rockstargames.gtasa/files/BulletTime/",
    "/storage/emulated/0/Android/data/com.rockstargames.gtasa/files/BulletTime/",
};
static void* texture = nullptr;
static std::atomic<bool> tapped{false};
static int finger = -1;
static bool active = false;
static float left = 0;
static double lastTime = 0;
static bool loaded = false;
static const char* folder = nullptr;

static double Now() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

// The game's "files" folder already exists; only BulletTime/ is created in it.
static void FindFolder() {
    for (const char* base : BASES) {
        mkdir(base, 0775);
        struct stat st;
        if (stat(base, &st) == 0) { folder = base; return; }
    }
}

static void Log(const char* text) {
    if (!folder) return;
    char path[300];
    snprintf(path, sizeof(path), "%sBulletTime.log", folder);
    if (FILE* f = fopen(path, "a")) { fprintf(f, "%s\n", text); fclose(f); }
}

static void LoadSettings() {
    struct { const char* key; float* v; } keys[] = {
        {"ButtonX", &btnX}, {"ButtonY", &btnY}, {"ButtonSize", &btnSize},
        {"BarX", &barX}, {"BarY", &barY}, {"BarWidth", &barW}, {"BarHeight", &barH},
        {"Speed", &speed}, {"Seconds", &seconds}};
    char path[300], line[100], key[40]; float v;
    for (const char* base : BASES) {
        snprintf(path, sizeof(path), "%sBulletTime.ini", base);
        if (FILE* f = fopen(path, "r")) {
            while (fgets(line, sizeof(line), f))
                if (sscanf(line, " %39[A-Za-z] = %f", key, &v) == 2)
                    for (auto& k : keys) if (!strcmp(key, k.key)) *k.v = v;
            fclose(f);
            return;
        }
    }
    for (const char* base : BASES) {   // first run: write defaults
        snprintf(path, sizeof(path), "%sBulletTime.ini", base);
        if (FILE* f = fopen(path, "w")) {
            for (auto& k : keys) fprintf(f, "%s = %g\n", k.key, *k.v);
            fclose(f);
            return;
        }
    }
}

static void LoadTexture() {
    char path[300]; int w = 0, h = 0, n;
    uint8_t* data = nullptr;
    for (const char* base : BASES) {
        snprintf(path, sizeof(path), "%sButton/stop_time.png", base);
        if ((data = stbi_load(path, &w, &h, &n, 4))) break;
    }
    if (!data) { Log("PNG not found or unreadable"); return; }
    RwImage* img = ImageCreate(w, h, 32);
    if (img && ImageAlloc(img)) {
        for (int y = 0; y < h; ++y) memcpy(img->pixels + y * img->stride, data + (h - 1 - y) * w * 4, w * 4);
        int rw, rh, rd, rf;
        FindFormat(img, 4 /* texture */, &rw, &rh, &rd, &rf);
        if (void* raster = RasterCreate(rw, rh, rd, rf)) {
            RasterSetFromImage(raster, img);
            texture = TextureCreate(raster);
        }
    }
    if (img) ImageDestroy(img);
    stbi_image_free(data);
    Log(texture ? "PNG loaded" : "PNG read, texture failed");
}

DECL_HOOKv(HudDraw) {
    HudDraw();
    double now = Now();
    float dt = (float)(now - lastTime);
    lastTime = now;
    if (dt > 0.1f) dt = 0.1f;          // pause menu / loading
    if (!loaded) {                     // once only: no file access while playing
        loaded = true;
        LoadSettings();
        LoadTexture();
    }
    if (!FindPlayerPed(0)) { if (active) { active = false; *timeScale = 1.0f; } return; }

    if (tapped.exchange(false)) {
        active = !active;
        if (active) left = seconds; else *timeScale = 1.0f;
    }
    if (active) {
        left -= dt;
        if (left <= 0) { active = false; *timeScale = 1.0f; }
        else *timeScale = speed;
    }

    float sx = screen->width / 640.0f, sy = screen->height / 448.0f;
    float cx = btnX * sx, cy = btnY * sy, half = btnSize * sy / 2;
    CRect button{cx - half, cy - half, cx + half, cy + half};
    CRGBA white{255, 255, 255, 255};
    if (texture) DrawSprite(&texture, button, white);
    else DrawRect(button, CRGBA{255, 0, 0, 160});   // red square = PNG not found

    if (active && seconds > 0) {
        float x = barX * sx, y = barY * sy, w = barW * sx, h = barH * sy;
        DrawRect(CRect{x - 3, y - h / 2 - 3, x + w + 3, y + h / 2 + 3}, CRGBA{0, 0, 0, 255});
        DrawRect(CRect{x, y - h / 2, x + w, y + h / 2}, CRGBA{0, 70, 0, 255});
        DrawRect(CRect{x, y - h / 2, x + w * (left / seconds), y + h / 2}, CRGBA{0, 255, 0, 255});
    }
}

DECL_HOOKv(TouchEvent, int type, int id, int x, int y) {   // 1 = up, 2 = down, 3 = move
    float sx = screen->width / 640.0f, sy = screen->height / 448.0f;
    float half = btnSize * sy / 2, dx = x - btnX * sx, dy = y - btnY * sy;
    if (type == 2 && dx >= -half && dx <= half && dy >= -half && dy <= half) {
        finger = id;
        tapped = true;
        return;                        // don't pass button touches to the game
    }
    if (id == finger) {
        if (type == 1) finger = -1;
        return;
    }
    TouchEvent(type, id, x, y);
}

ON_MOD_LOAD() {
    void* game = aml->GetLibHandle("libGTASA.so");
    if (!game) return;
    FindFolder();
    Log("mod loaded");
#define SYM(var, name) var = reinterpret_cast<decltype(var)>(aml->GetSym(game, name)); if (!var) return
    SYM(DrawRect, "_ZN9CSprite2d8DrawRectERK5CRectRK5CRGBA");
    SYM(DrawSprite, "_ZN9CSprite2d4DrawERK5CRectRK5CRGBA");
    SYM(ImageCreate, "_Z13RwImageCreateiii");
    SYM(ImageAlloc, "_Z21RwImageAllocatePixelsP7RwImage");
    SYM(ImageDestroy, "_Z14RwImageDestroyP7RwImage");
    SYM(FindFormat, "_Z23RwImageFindRasterFormatP7RwImageiPiS1_S1_S1_");
    SYM(RasterCreate, "_Z14RwRasterCreateiiii");
    SYM(RasterSetFromImage, "_Z20RwRasterSetFromImageP8RwRasterP7RwImage");
    SYM(TextureCreate, "_Z15RwTextureCreateP8RwRaster");
    SYM(FindPlayerPed, "_Z13FindPlayerPedi");
    SYM(timeScale, "_ZN6CTimer13ms_fTimeScaleE");
    SYM(screen, "RsGlobal");
    HOOK(HudDraw, aml->GetSym(game, "_ZN4CHud4DrawEv"));
    HOOK(TouchEvent, aml->GetSym(game, "_Z14AND_TouchEventiiii"));
}
