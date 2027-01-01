#include <mod/amlmod.h>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cmath>
#include <dlfcn.h>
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
// Screen tint while slow motion is used in a vehicle: colour 0-255, alpha 0 = invisible
static float tintR = 40, tintG = 255, tintB = 80, tintAlpha = 45;
static float vignette = 1;         // strength of effect/vignette.png, 0..1
static void* vignetteTex = nullptr;
static float grip = 1.6f;          // tyre grip while the ability runs, 1 = normal
static float volume = 0.8f;        // ability sounds, 0 = off
static float barR = 0, barG = 255, barB = 0;   // meter colour
static float recharge = 30;        // seconds to refill an empty meter
static float energy = 1, blend = 0; // meter 0..1, and fade in/out 0..1
static bool inCar = false;         // the ability was started in a vehicle
static void* (*FindPlayerVehicle)(int, bool);

static const char* BASES[] = {
    "/storage/emulated/0/Android_unprotected/data/com.rockstargames.gtasa/files/BulletTime/",
    "/storage/emulated/0/Android/data/com.rockstargames.gtasa/files/BulletTime/",
};
static void* texOff = nullptr;   // icon + red slash
static void* texOn = nullptr;    // icon + green ring and dot
static std::atomic<double> drawnAt{0};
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
        {"Speed", &speed}, {"Seconds", &seconds},
        {"TintR", &tintR}, {"TintG", &tintG}, {"TintB", &tintB}, {"TintAlpha", &tintAlpha}, {"Recharge", &recharge}, {"BarR", &barR}, {"BarG", &barG}, {"BarB", &barB}, {"Vignette", &vignette}, {"Grip", &grip}, {"SoundVolume", &volume}};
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

// Blends one colour over a pixel; cover is 0..1 (soft edges).
static void Blend(uint8_t* p, int r, int g, int b, float cover) {
    if (cover <= 0) return;
    if (cover > 1) cover = 1;
    float old = p[3] / 255.0f * (1 - cover), out = cover + old;
    p[0] = (uint8_t)((r * cover + p[0] * old) / out + 0.5f);
    p[1] = (uint8_t)((g * cover + p[1] * old) / out + 0.5f);
    p[2] = (uint8_t)((b * cover + p[2] * old) / out + 0.5f);
    p[3] = (uint8_t)(out * 255 + 0.5f);
}

// Draws the button state on an RGBA image (first row = top).
static void Decorate(uint8_t* data, int w, int h, bool on) {
    float size = (float)(w < h ? w : h);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            float dx = x + 0.5f - w / 2.0f, dy = y + 0.5f - h / 2.0f;
            float dist = sqrtf(dx * dx + dy * dy);
            uint8_t* p = data + (y * w + x) * 4;
            if (on) {   // ring on the edge + centre dot
                Blend(p, 40, 210, 90, size * 0.030f - fabsf(dist - size * 0.443f) + 0.5f);
                Blend(p, 40, 210, 90, size * 0.060f - dist + 0.5f);
            } else {    // slash: top-left to bottom-right
                float along = (dx + dy) * 0.70711f, across = fabsf(dx - dy) * 0.70711f;
                float extra = fmaxf(fabsf(along) - size * 0.40f, 0);   // rounded ends
                float d = sqrtf(across * across + extra * extra);
                Blend(p, 225, 50, 40, size * 0.038f - d + 0.5f);
            }
        }
}

static void* MakeTexture(const uint8_t* data, int w, int h) {
    void* result = nullptr;
    RwImage* img = ImageCreate(w, h, 32);
    if (img && ImageAlloc(img)) {
        for (int y = 0; y < h; ++y) memcpy(img->pixels + y * img->stride, data + (h - 1 - y) * w * 4, w * 4);
        int rw, rh, rd, rf;
        FindFormat(img, 4 /* texture */, &rw, &rh, &rd, &rf);
        if (void* raster = RasterCreate(rw, rh, rd, rf)) {
            RasterSetFromImage(raster, img);
            result = TextureCreate(raster);
        }
    }
    if (img) ImageDestroy(img);
    return result;
}

static void LoadVignette() {
    char path[300]; int w = 0, h = 0, n;
    uint8_t* data = nullptr;
    for (const char* base : BASES) {
        snprintf(path, sizeof(path), "%seffect/vignette.png", base);
        if ((data = stbi_load(path, &w, &h, &n, 4))) break;
    }
    if (!data) { Log("vignette.png not found"); return; }
    const int N = 256;                 // power of two, safe on every GPU
    static uint8_t out[N * N * 4];
    for (int y = 0; y < N; ++y)
        for (int x = 0; x < N; ++x)
            memcpy(out + (y * N + x) * 4, data + ((y * h / N) * w + x * w / N) * 4, 4);
    stbi_image_free(data);
    vignetteTex = MakeTexture(out, N, N);
    Log(vignetteTex ? "vignette loaded" : "vignette texture failed");
}

static void LoadTexture() {
    char path[300]; int w = 0, h = 0, n;
    uint8_t* data = nullptr;
    for (const char* base : BASES) {
        snprintf(path, sizeof(path), "%sButton/stop_time.png", base);
        if ((data = stbi_load(path, &w, &h, &n, 4))) break;
    }
    if (!data) { Log("PNG not found or unreadable"); return; }
    size_t bytes = (size_t)w * h * 4;
    uint8_t* copy = new uint8_t[bytes];
    memcpy(copy, data, bytes);
    Decorate(data, w, h, false);
    Decorate(copy, w, h, true);
    texOff = MakeTexture(data, w, h);
    texOn = MakeTexture(copy, w, h);
    delete[] copy;
    stbi_image_free(data);
    Log(texOff && texOn ? "PNG loaded" : "PNG read, texture failed");
}

// Sounds are generated here and played through the game's own OpenAL library.
static void (*alPlay)(unsigned);
static void (*alGain)(unsigned, int, float);
static unsigned sounds[2];

static void MakeSounds() {
    void* al = dlopen("libOpenAL64.so", RTLD_NOW);
    if (!al) return;
    auto genBuffers = (void (*)(int, unsigned*))dlsym(al, "alGenBuffers");
    auto bufferData = (void (*)(unsigned, int, const void*, int, int))dlsym(al, "alBufferData");
    auto genSources = (void (*)(int, unsigned*))dlsym(al, "alGenSources");
    auto sourcei = (void (*)(unsigned, int, int))dlsym(al, "alSourcei");
    auto gain = (void (*)(unsigned, int, float))dlsym(al, "alSourcef");
    auto play = (void (*)(unsigned))dlsym(al, "alSourcePlay");
    if (!genBuffers || !bufferData || !genSources || !sourcei || !gain || !play) return;
    const int RATE = 22050, N = RATE * 7 / 10;
    static int16_t pcm[N];
    unsigned buffers[2];
    genBuffers(2, buffers);
    genSources(2, sounds);
    for (int k = 0; k < 2; ++k) {          // 0 = start (falling), 1 = stop (rising)
        float phase = 0, noise = 0;
        uint32_t seed = 12345;
        for (int i = 0; i < N; ++i) {
            float t = (float)i / N, p = k == 0 ? t : 1 - t;
            phase += 6.2831853f * (420 - 360 * p) / RATE;
            seed = seed * 1103515245 + 12345;
            noise += ((int)((seed >> 16) & 0x7fff) - 16384 - noise) * (0.25f - 0.22f * p);
            float env = fminf(1.0f, fminf(i / 400.0f, (N - i) / 4000.0f));
            pcm[i] = (int16_t)((sinf(phase) * 11000 + noise * 0.8f) * env);
        }
        bufferData(buffers[k], 0x1101 /* mono16 */, pcm, sizeof(pcm), RATE);
        sourcei(sounds[k], 0x202 /* relative */, 1);
        sourcei(sounds[k], 0x1009 /* buffer */, (int)buffers[k]);
    }
    alPlay = play;
    alGain = gain;
}

static void PlayAbility(int which) {
    if (!alPlay || volume <= 0) return;
    alGain(sounds[which], 0x100A /* gain */, volume);
    alPlay(sounds[which]);
}

// More tyre grip for the player's vehicle only, so it turns and holds the road better.
static float Boost(void* vehicle) {
    if (!active || !inCar || vehicle != FindPlayerVehicle(-1, false)) return 1.0f;
    return grip < 1 ? 1 : grip > 2.5f ? 2.5f : grip;
}

DECL_HOOKv(CarWheel, void* self, void* fwd, void* right, void* speed, void* point, int onGround,
           float thrust, float brake, float adhesion, char id, float* wheelSpeed, void* state,
           uint16_t status) {
    CarWheel(self, fwd, right, speed, point, onGround, thrust, brake, adhesion * Boost(self),
             id, wheelSpeed, state, status);
}

DECL_HOOKv(BikeWheel, void* self, void* fwd, void* right, void* speed, void* point, int onGround,
           float thrust, float brake, float adhesion, float destab, char id, float* wheelSpeed,
           void* state, int special, uint16_t status) {
    BikeWheel(self, fwd, right, speed, point, onGround, thrust, brake, adhesion * Boost(self),
              destab, id, wheelSpeed, state, special, status);
}

// When the ability may be used
static bool (*IsWideScreen)();
static void* (*GetPad)(int);
static bool (*GetTarget)(void*, bool);
static int (*Appearance)(const void*);
static bool* cutscene;
static bool* displayHud;
static uint8_t* menusOpen;          // weapon shops and other script menus
static double aimedAt = -10;

static bool Cinematic() {
    return *cutscene || IsWideScreen() || !*displayHud || *menusOpen > 0;
}

static uint8_t Byte(float v) { return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v; }

DECL_HOOKv(HudDraw) {
    // Drawn before the HUD, so the bars and radar stay clear on top of the tint.
    if (blend > 0.01f && !Cinematic()) {   // in vehicles and on foot
        float W = (float)screen->width, H = (float)screen->height;
        DrawRect(CRect{0, 0, W, H},
                 CRGBA{Byte(tintR), Byte(tintG), Byte(tintB), Byte(tintAlpha * blend)});
        if (vignetteTex) {                  // the image stretched over the whole screen
            float v = vignette < 0 ? 0 : vignette > 1 ? 1 : vignette;
            DrawSprite(&vignetteTex, CRect{0, 0, W, H},
                       CRGBA{255, 255, 255, Byte(255 * v * blend)});
        }
    }
    HudDraw();
    double now = Now();
    float dt = (float)(now - lastTime);
    lastTime = now;
    if (dt > 0.1f) dt = 0.1f;          // pause menu / loading
    if (!loaded) {                     // once only: no file access while playing
        loaded = true;
        LoadSettings();
        LoadTexture();
        LoadVignette();
        MakeSounds();
    }
    if (!FindPlayerPed(0)) {
        if (active || blend > 0) *timeScale = 1.0f;
        active = false; blend = 0;
        return;
    }
    void* vehicle = FindPlayerVehicle(-1, false);
    bool driving = vehicle != nullptr;
    bool wasActive = active;
    bool cinematic = Cinematic();
    if (!driving && GetTarget(GetPad(0), false)) aimedAt = now;
    int kind = driving ? Appearance(vehicle) : 0;      // 1 car, 2 bike, 3 heli, 4 boat, 5 plane
    bool usable = !cinematic && (driving ? (kind == 1 || kind == 2) : now - aimedAt < 0.15);

    bool pressed = tapped.exchange(false);
    if (pressed && usable) {
        if (active) active = false;
        else if (energy > 0.05f) { active = true; inCar = driving; }
    }
    if (active && (!usable || (inCar && !driving))) active = false;
    if (active) inCar = driving;
    if (active) {
        if (seconds > 0) energy -= dt / seconds;
        if (energy <= 0) { energy = 0; active = false; }
    } else if (recharge > 0) {
        energy += dt / recharge;
        if (energy > 1) energy = 1;
    }
    if (active != wasActive) PlayAbility(active ? 0 : 1);
    float before = blend;                              // smooth slow down and speed up
    blend += (active ? 4 : -4) * dt;
    blend = blend < 0 ? 0 : blend > 1 ? 1 : blend;
    if (cinematic || (!driving && !usable)) blend = 0; // walking: off at once
    if (blend > 0 || before > 0) *timeScale = 1.0f - (1.0f - speed) * blend;

    if (!usable) return;                 // no button or bar; touches go to the game

    float sx = screen->width / 640.0f, sy = screen->height / 448.0f;
    float cx = btnX * sx, cy = btnY * sy, half = btnSize * sy / 2;
    CRect button{cx - half, cy - half, cx + half, cy + half};
    CRGBA white{255, 255, 255, 255};
    void** tex = active ? &texOn : &texOff;
    if (*tex) DrawSprite(tex, button, white);
    else DrawRect(button, CRGBA{255, 0, 0, 160});   // red square = PNG not found
    drawnAt = now;

    if (active || energy < 1) {
        float x = barX * sx, y = barY * sy, w = barW * sx, h = barH * sy;
        DrawRect(CRect{x - 3, y - h / 2 - 3, x + w + 3, y + h / 2 + 3}, CRGBA{0, 0, 0, 255});
        DrawRect(CRect{x, y - h / 2, x + w, y + h / 2}, CRGBA{Byte(barR / 3), Byte(barG / 3), Byte(barB / 3), 255});
        DrawRect(CRect{x, y - h / 2, x + w * energy, y + h / 2}, CRGBA{Byte(barR), Byte(barG), Byte(barB), 255});
    }
}

DECL_HOOKv(TouchEvent, int type, int id, int x, int y) {   // 1 = up, 2 = down, 3 = move
    float sx = screen->width / 640.0f, sy = screen->height / 448.0f;
    float half = btnSize * sy / 2, dx = x - btnX * sx, dy = y - btnY * sy;
    if (type == 2 && Now() - drawnAt < 0.2 && dx >= -half && dx <= half && dy >= -half && dy <= half) {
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
    SYM(FindPlayerVehicle, "_Z17FindPlayerVehicleib");
    SYM(IsWideScreen, "_Z12IsWideScreenv");
    SYM(GetPad, "_ZN4CPad6GetPadEi");
    SYM(GetTarget, "_ZN4CPad9GetTargetEb");
    SYM(Appearance, "_ZNK8CVehicle20GetVehicleAppearanceEv");
    SYM(cutscene, "_ZN12CCutsceneMgr10ms_runningE");
    SYM(displayHud, "_ZN11CTheScripts11bDisplayHudE");
    SYM(menusOpen, "_ZN11CMenuSystem16num_menus_in_useE");
    SYM(timeScale, "_ZN6CTimer13ms_fTimeScaleE");
    SYM(screen, "RsGlobal");
    HOOK(CarWheel, aml->GetSym(game, "_ZN8CVehicle12ProcessWheelER7CVectorS1_S1_S1_ifffcPfP11tWheelStatet"));
    HOOK(BikeWheel, aml->GetSym(game, "_ZN8CVehicle16ProcessBikeWheelER7CVectorS1_S1_S1_iffffcPfP11tWheelState17eBikeWheelSpecialt"));
    HOOK(HudDraw, aml->GetSym(game, "_ZN4CHud4DrawEv"));
    HOOK(TouchEvent, aml->GetSym(game, "_Z14AND_TouchEventiiii"));
}
