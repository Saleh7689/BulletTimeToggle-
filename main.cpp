#include <mod/amlmod.h>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <sys/stat.h>
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include "stb_image.h"

MYMOD(net.custom.armourtoggle, ArmourToggle, 1.0, Me)

struct CRect { float x1, y1, x2, y2; };
struct CRGBA { uint8_t r, g, b, a; };
struct RwImage { int flags, width, height, depth, stride; uint8_t* pixels; void* palette; };
struct RsGlobalT { const char* name; int width, height; };

static void (*DrawSprite)(void**, const CRect&, const CRGBA&);
static RwImage* (*ImageCreate)(int, int, int);
static RwImage* (*ImageAlloc)(RwImage*);
static int (*ImageDestroy)(RwImage*);
static RwImage* (*FindFormat)(RwImage*, int, int*, int*, int*, int*);
static void* (*RasterCreate)(int, int, int, int);
static void* (*RasterSetFromImage)(void*, RwImage*);
static void* (*TextureCreate)(void*);
static uint8_t* (*FindPlayerPed)(int);
static void* (*FindPlayerVehicle)(int, bool);
static float* timeScale;
static RsGlobalT* screen;
static uint8_t* camera;
static bool* cutscene;

// Settings (screen = 640 x 448): icon centre and height
static float iconX = 170, iconY = 336, iconSize = 60;
static const int ARMOUR = 0x6B4;       // CPed armour in this 64-bit libGTASA

static const char* BASES[] = {
    "/storage/emulated/0/Android_unprotected/data/com.rockstargames.gtasa/files/ArmourToggle/",
    "/storage/emulated/0/Android/data/com.rockstargames.gtasa/files/ArmourToggle/",
};
static void* texture = nullptr;
static bool loaded = false;
static float saved = 0;                // armour taken off
static std::atomic<bool> tapped{false};
static std::atomic<double> drawnAt{-10};
static int finger = -1;

static double Now() { timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

static void Load() {
    char path[300], line[100], key[40]; float v;
    for (const char* base : BASES) {
        mkdir(base, 0775);
        snprintf(path, sizeof(path), "%sArmourToggle.ini", base);
        if (FILE* f = fopen(path, "r")) {
            while (fgets(line, sizeof(line), f))
                if (sscanf(line, " %39[A-Za-z] = %f", key, &v) == 2) {
                    if (!strcmp(key, "IconX")) iconX = v;
                    if (!strcmp(key, "IconY")) iconY = v;
                    if (!strcmp(key, "IconSize")) iconSize = v;
                }
            fclose(f);
        } else if (FILE* out = fopen(path, "w")) {
            fprintf(out, "IconX = %g\nIconY = %g\nIconSize = %g\n", iconX, iconY, iconSize);
            fclose(out);
        }
    }
    int w = 0, h = 0, n;
    uint8_t* data = nullptr;
    for (const char* base : BASES) {
        snprintf(path, sizeof(path), "%sarmour_icon.png", base);
        if ((data = stbi_load(path, &w, &h, &n, 4))) break;
    }
    if (!data) return;
    RwImage* img = ImageCreate(w, h, 32);
    if (img && ImageAlloc(img)) {
        for (int y = 0; y < h; ++y)
            memcpy(img->pixels + y * img->stride, data + (h - 1 - y) * w * 4, w * 4);
        int rw, rh, rd, rf;
        FindFormat(img, 4, &rw, &rh, &rd, &rf);
        if (void* raster = RasterCreate(rw, rh, rd, rf)) {
            RasterSetFromImage(raster, img);
            texture = TextureCreate(raster);
        }
    }
    if (img) ImageDestroy(img);
    stbi_image_free(data);
}

DECL_HOOKv(HudDraw) {
    HudDraw();
    if (!loaded) { loaded = true; Load(); }
    uint8_t* ped = FindPlayerPed(0);
    bool pressed = tapped.exchange(false);
    // The weapon wheel slows time. Aiming is excluded, so bullet time does not show the icon.
    if (!ped || !texture || *cutscene || *timeScale >= 0.95f || FindPlayerVehicle(-1, false)
        || *reinterpret_cast<uint16_t*>(camera + 0x80C) != 0) return;

    float* armour = reinterpret_cast<float*>(ped + ARMOUR);
    if (pressed) {
        if (*armour > 0) { saved = *armour; *armour = 0; }        // take off
        else if (saved > 0) { *armour = saved; saved = 0; }       // put on
    }
    if (*armour <= 0 && saved <= 0) return;                       // no vest owned

    float sx = screen->width / 640.0f, sy = screen->height / 448.0f;
    float cx = iconX * sx, cy = iconY * sy, half = iconSize * sy / 2;
    uint8_t shade = *armour > 0 ? 255 : 90;                       // faded = taken off
    DrawSprite(&texture, CRect{cx - half, cy - half, cx + half, cy + half},
               CRGBA{shade, shade, shade, 255});
    drawnAt = Now();
}

DECL_HOOKv(TouchEvent, int type, int id, int x, int y) {
    float sx = screen->width / 640.0f, sy = screen->height / 448.0f;
    float half = iconSize * sy / 2, dx = x - iconX * sx, dy = y - iconY * sy;
    if (type == 2 && Now() - drawnAt < 0.2 && dx >= -half && dx <= half && dy >= -half && dy <= half) {
        finger = id;
        tapped = true;
        return;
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
#define SYM(var, name) var = reinterpret_cast<decltype(var)>(aml->GetSym(game, name)); if (!var) return
    SYM(DrawSprite, "_ZN9CSprite2d4DrawERK5CRectRK5CRGBA");
    SYM(ImageCreate, "_Z13RwImageCreateiii");
    SYM(ImageAlloc, "_Z21RwImageAllocatePixelsP7RwImage");
    SYM(ImageDestroy, "_Z14RwImageDestroyP7RwImage");
    SYM(FindFormat, "_Z23RwImageFindRasterFormatP7RwImageiPiS1_S1_S1_");
    SYM(RasterCreate, "_Z14RwRasterCreateiiii");
    SYM(RasterSetFromImage, "_Z20RwRasterSetFromImageP8RwRasterP7RwImage");
    SYM(TextureCreate, "_Z15RwTextureCreateP8RwRaster");
    SYM(FindPlayerPed, "_Z13FindPlayerPedi");
    SYM(FindPlayerVehicle, "_Z17FindPlayerVehicleib");
    SYM(timeScale, "_ZN6CTimer13ms_fTimeScaleE");
    SYM(screen, "RsGlobal");
    SYM(camera, "TheCamera");
    SYM(cutscene, "_ZN12CCutsceneMgr10ms_runningE");
    HOOK(HudDraw, aml->GetSym(game, "_ZN4CHud4DrawEv"));
    HOOK(TouchEvent, aml->GetSym(game, "_Z14AND_TouchEventiiii"));
}
