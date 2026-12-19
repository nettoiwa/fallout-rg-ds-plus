#include "platform/rgds/rgds_dualscreen.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#ifndef _WIN32
#include <dirent.h>
#include <drm/drm.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

#include "game/art.h"
#include "game/combat.h"
#include "game/critter.h"
#include "game/display.h"
#include "game/game.h"
#include "game/gmouse.h"
#include "game/gsound.h"
#include "game/intface.h"
#include "game/inventry.h"
#include "game/item.h"
#include "game/main.h"
#include "game/mainmenu.h"
#include "game/map.h"
#include "game/message.h"
#include "game/object.h"
#include "game/proto_types.h"
#include "game/scripts.h"
#include "game/stat.h"
#include "game/stat_defs.h"
#include "int/intrpret.h"
#include "int/movie.h"
#include "plib/color/color.h"
#include "plib/gnw/gnw.h"
#include "plib/gnw/grbuf.h"
#include "plib/gnw/input.h"
#include "plib/gnw/kb.h"
#include "plib/gnw/mouse.h"
#include "plib/gnw/svga.h"
#include "plib/gnw/text.h"

namespace fallout {

namespace {

constexpr int kTopW = 640;
constexpr int kTopH = 480;
constexpr int kMaxDrmObjects = 64;
constexpr int kLogCapacity = 48;

constexpr int kMapX = 247;
constexpr int kMapY = 18;
constexpr int kStatusY = 394;
constexpr int kStatusH = 68;
constexpr int kMapW = 375;
constexpr int kMapH = kStatusY - kMapY - 9;

// --- Log ring buffer ---
std::mutex gLogMutex;
std::string gLogLines[kLogCapacity];
int gLogHead = 0;
int gLogCount = 0;
uint32_t gLogSeq = 0;

// --- Top 8-bit & 32-bit buffers ---
std::vector<uint8_t> gTopBuf8(kTopW * kTopH, 0);
std::vector<uint32_t> gTopCanvas(kTopW * kTopH, 0);
uint32_t gBrightPalette[256]{};
bool gHasBrightPalette = false;

uint32_t gLastStateHash = 0;
Uint32 gLastTopUpdateMs = 0;
bool gTopInitialized = false;
int gInitAttempts = 0;
Uint32 gNextInitRetryMs = 0;

// --- Motion Sensor scanner state on top automap ---
bool gScannerActive = false;
int gScannerMapIdx = -1;
int gScannerElev = -1;

// --- Cached Fallout 1 FRM assets ---
struct CachedFrm {
    std::vector<uint8_t> pixels;
    int width = 0;
    int height = 0;
    bool loaded = false;
};

CachedFrm gApGreen;
CachedFrm gApYellow;
CachedFrm gApRed;
CachedFrm gFrmMetal;     // 32: unlabelled weapon panel
bool gMetalRequested = false;

bool loadFrmAsset(int artNum, CachedFrm& out)
{
    if (out.loaded) return true;
    CacheEntry* handle = nullptr;
    int fid = art_id(OBJ_TYPE_INTERFACE, artNum, 0, 0, 0);
    Art* art = art_ptr_lock(fid, &handle);
    if (!art) return false;
    int w = art_frame_width(art, 0, 0);
    int h = art_frame_length(art, 0, 0);
    unsigned char* data = art_frame_data(art, 0, 0);
    if (data && w > 0 && h > 0) {
        out.width = w;
        out.height = h;
        out.pixels.assign(data, data + (w * h));
        out.loaded = true;
    }
    art_ptr_unlock(handle);
    return out.loaded;
}

void ensureAssetsLoaded()
{
    if (interfaceWindow == -1) return; // Wait until art_init() / intface_init() completes
    if (gMetalRequested) return;
    gMetalRequested = true;
    loadFrmAsset(32, gFrmMetal);
    loadFrmAsset(83, gApGreen);
    loadFrmAsset(84, gApYellow);
    loadFrmAsset(85, gApRed);
}

void updateBrightPalette()
{
    // Read directly from Fallout's master color.pal (cmap[768], 6-bit RGB)
    // so movie palettes and screen fades never corrupt the Pip-Boy top screen.
    unsigned sum = 0;
    for (int i = 3; i < 768; ++i) {
        sum += cmap[i];
    }
    if (sum > 8000) {
        for (int i = 0; i < 256; ++i) {
            uint32_t r = static_cast<uint32_t>(cmap[i * 3 + 0]) << 2;
            uint32_t g = static_cast<uint32_t>(cmap[i * 3 + 1]) << 2;
            uint32_t b = static_cast<uint32_t>(cmap[i * 3 + 2]) << 2;
            gBrightPalette[i] = (r << 16) | (g << 8) | b;
        }
        gHasBrightPalette = true;
    }
}

// --- 8-bit buffer drawing helpers ---
void fillRect8(uint8_t* buf, int stride, int w, int h, int rx, int ry, int rw, int rh, uint8_t col)
{
    int x0 = std::max(0, rx);
    int y0 = std::max(0, ry);
    int x1 = std::min(w, rx + rw);
    int y1 = std::min(h, ry + rh);
    for (int y = y0; y < y1; ++y) {
        std::memset(buf + y * stride + x0, col, static_cast<size_t>(x1 - x0));
    }
}

void drawBevel8(uint8_t* buf, int stride, int w, int h, int rx, int ry, int rw, int rh, uint8_t lightCol, uint8_t darkCol)
{
    // Recessed or raised metallic bevel
    fillRect8(buf, stride, w, h, rx, ry, rw, 1, darkCol);
    fillRect8(buf, stride, w, h, rx, ry, 1, rh, darkCol);
    fillRect8(buf, stride, w, h, rx, ry + rh - 1, rw, 1, lightCol);
    fillRect8(buf, stride, w, h, rx + rw - 1, ry, 1, rh, lightCol);
}

enum class Gesture { Idle, WorldPending, UiPending, UiDrag, Context, Scroll, Ignored };

struct TouchSample {
    int x;
    int y;
    int buttons;
    RgdsTouchAction world;
};

constexpr int kTouchSlop = 8;
constexpr int kWorldTouchSlop = 16;
constexpr Uint32 kHoldMs = 430;
Gesture gGesture = Gesture::Idle;
SDL_FingerID gPrimaryFinger = 0;
SDL_FingerID gScrollFinger = 0;
bool gHasScrollFinger = false;
int gTouchWindow = -1;
int gStartX = 0, gStartY = 0;
int gFingerX = 0, gFingerY = 0;
int gScrollX = 0, gScrollY = 0;
Uint32 gDownMs = 0;
std::deque<TouchSample> gTouchSamples;
RgdsTouchAction gTouchAction = RgdsTouchAction::None;
RgdsTouchAction gHoldAction = RgdsTouchAction::None;
int gTouchWheelX = 0, gTouchWheelY = 0;
bool gDiagnosticDown = false;
int gDiagnosticX = 0, gDiagnosticY = 0;

void queueClick(int x, int y, RgdsTouchAction world)
{
    // A window transition can consume the first hover while GNW leaves the old control.
    if (world == RgdsTouchAction::UiTap) {
        gTouchSamples.push_back({x, y, 0, RgdsTouchAction::None});
        gTouchSamples.push_back({x, y, 0, RgdsTouchAction::None});
    }
    gTouchSamples.push_back({x, y, MOUSE_STATE_LEFT_BUTTON_DOWN, world});
    gTouchSamples.push_back({x, y, 0, world});
}

int gTouchSwapAxes = 0;
int gTouchFlipX = 0;
int gTouchFlipY = 0;
bool gTouchEnvLoaded = false;

void loadTouchEnv()
{
    if (gTouchEnvLoaded) return;
    gTouchEnvLoaded = true;
    if (const char* v = std::getenv("RGDS_TOUCH_SWAP")) gTouchSwapAxes = std::atoi(v);
    if (const char* v = std::getenv("RGDS_TOUCH_FLIP_X")) gTouchFlipX = std::atoi(v);
    if (const char* v = std::getenv("RGDS_TOUCH_FLIP_Y")) gTouchFlipY = std::atoi(v);
}

// --- DRM Secondary Scanout (Linux) ---
#ifndef _WIN32

struct DrmDumbBuffer {
    struct drm_mode_create_dumb dumb{};
    uint32_t fb = 0;
    uint32_t* pixels = nullptr;
};

struct DrmSecondary {
    int fd = -1;
    int active = 0;
    int rotation = 0;
    uint32_t connector = 0;
    uint32_t restore_connector = 0;
    struct drm_mode_crtc saved{};
    struct drm_mode_crtc output{};
    DrmDumbBuffer front{};
    DrmDumbBuffer back{};
    unsigned src_w = 0, src_h = 0;
    unsigned x_index[2048]{};
    unsigned y_index[2048]{};

    std::thread thread;
    std::mutex mutex;
    std::condition_variable cv;
    bool running = false;
    bool hasPending = false;
    std::vector<uint32_t> pendingPixels;
    int pendingW = 0, pendingH = 0;
};

DrmSecondary gDrm;

int ioctlDrm(int fd, unsigned long op, void* data)
{
    return ioctl(fd, op, data);
}

bool getEncoder(int fd, uint32_t id, struct drm_mode_get_encoder* enc)
{
    std::memset(enc, 0, sizeof(*enc));
    enc->encoder_id = id;
    return id && ioctlDrm(fd, DRM_IOCTL_MODE_GETENCODER, enc) == 0;
}

bool getConnector(int fd, uint32_t id, struct drm_mode_get_connector* con)
{
    std::memset(con, 0, sizeof(*con));
    con->connector_id = id;
    return ioctlDrm(fd, DRM_IOCTL_MODE_GETCONNECTOR, con) == 0;
}

void destroyBuffer(int fd, DrmDumbBuffer& b)
{
    if (b.pixels) {
        munmap(b.pixels, b.dumb.size);
        b.pixels = nullptr;
    }
    if (b.fb) {
        ioctlDrm(fd, DRM_IOCTL_MODE_RMFB, &b.fb);
        b.fb = 0;
    }
    if (b.dumb.handle) {
        struct drm_mode_destroy_dumb destroy{};
        destroy.handle = b.dumb.handle;
        ioctlDrm(fd, DRM_IOCTL_MODE_DESTROY_DUMB, &destroy);
        b.dumb.handle = 0;
    }
}

bool allocateBuffer(int fd, const struct drm_mode_crtc& crtc, DrmDumbBuffer& b)
{
    std::memset(&b, 0, sizeof(b));
    b.dumb.width = crtc.mode.hdisplay;
    b.dumb.height = crtc.mode.vdisplay;
    b.dumb.bpp = 32;
    if (ioctlDrm(fd, DRM_IOCTL_MODE_CREATE_DUMB, &b.dumb) != 0) {
        return false;
    }
    struct drm_mode_fb_cmd fb{};
    fb.width = b.dumb.width;
    fb.height = b.dumb.height;
    fb.pitch = b.dumb.pitch;
    fb.bpp = 32;
    fb.depth = 24;
    fb.handle = b.dumb.handle;
    if (ioctlDrm(fd, DRM_IOCTL_MODE_ADDFB, &fb) != 0) {
        destroyBuffer(fd, b);
        return false;
    }
    b.fb = fb.fb_id;
    struct drm_mode_map_dumb map{};
    map.handle = b.dumb.handle;
    if (ioctlDrm(fd, DRM_IOCTL_MODE_MAP_DUMB, &map) != 0) {
        destroyBuffer(fd, b);
        return false;
    }
    void* addr = mmap(nullptr, b.dumb.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, map.offset);
    if (addr == MAP_FAILED) {
        destroyBuffer(fd, b);
        return false;
    }
    b.pixels = static_cast<uint32_t*>(addr);
    std::memset(b.pixels, 0, b.dumb.size);
    return true;
}

void updateScale(unsigned srcW, unsigned srcH)
{
    if (gDrm.src_w == srcW && gDrm.src_h == srcH) return;
    gDrm.src_w = srcW;
    gDrm.src_h = srcH;
    unsigned w = gDrm.front.dumb.width;
    unsigned h = gDrm.front.dumb.height;
    int rot = gDrm.rotation;
    bool transposed = (rot == 90 || rot == 270);
    unsigned xMax = transposed ? srcH : srcW;
    unsigned yMax = transposed ? srcW : srcH;
    for (unsigned x = 0; x < w && x < 2048; ++x) {
        unsigned sx = (x * xMax) / w;
        if (rot == 180 || rot == 270) sx = xMax - 1 - sx;
        gDrm.x_index[x] = sx;
    }
    for (unsigned y = 0; y < h && y < 2048; ++y) {
        unsigned sy = (y * yMax) / h;
        if (rot == 90 || rot == 180) sy = yMax - 1 - sy;
        gDrm.y_index[y] = sy;
    }
}

bool selectSecondaryScreen(int fd, struct drm_mode_crtc* outCrtc)
{
    struct drm_mode_card_res res{};
    uint32_t connectors[kMaxDrmObjects]{};
    uint32_t crtcs[kMaxDrmObjects]{};
    if (ioctlDrm(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) != 0 ||
        res.count_connectors < 2 || res.count_connectors > kMaxDrmObjects ||
        !res.count_crtcs || res.count_crtcs > 32) {
        return false;
    }
    res.connector_id_ptr = reinterpret_cast<uintptr_t>(connectors);
    res.crtc_id_ptr = reinterpret_cast<uintptr_t>(crtcs);
    res.count_fbs = 0;
    res.count_encoders = 0;
    if (ioctlDrm(fd, DRM_IOCTL_MODE_GETRESOURCES, &res) != 0) {
        return false;
    }

    uint32_t primaryCrtc = 0;
    uint32_t primaryConId = 0;
    struct drm_mode_get_connector target{};
    uint32_t targetId = 0;

    int forceTypeId = 0;
    if (const char* v = std::getenv("RGDS_TOP_CONNECTOR_ID")) {
        forceTypeId = std::atoi(v);
    }

    for (unsigned i = 0; i < res.count_connectors; ++i) {
        struct drm_mode_get_connector con{};
        struct drm_mode_get_encoder enc{};
        if (!getConnector(fd, connectors[i], &con) || con.connection != 1) continue;
        if (getEncoder(fd, con.encoder_id, &enc) && enc.crtc_id) {
            struct drm_mode_crtc c{};
            c.crtc_id = enc.crtc_id;
            if (ioctlDrm(fd, DRM_IOCTL_MODE_GETCRTC, &c) == 0 && c.fb_id != 0) {
                if (forceTypeId != 0 && static_cast<int>(con.connector_type_id) == forceTypeId) {
                } else if (!primaryCrtc) {
                    primaryCrtc = enc.crtc_id;
                    primaryConId = con.connector_id;
                }
            }
        }
    }

    if (!primaryCrtc) return false;

    for (unsigned i = 0; i < res.count_connectors; ++i) {
        struct drm_mode_get_connector con{};
        if (!getConnector(fd, connectors[i], &con) || con.connection != 1) continue;
        if (con.connector_id == primaryConId) continue;
        if (forceTypeId != 0 && static_cast<int>(con.connector_type_id) != forceTypeId) continue;
        target = con;
        targetId = con.connector_id;
        break;
    }

    if (!targetId || !target.count_modes || target.count_modes > kMaxDrmObjects ||
        !target.count_encoders || target.count_encoders > kMaxDrmObjects) {
        return false;
    }

    struct drm_mode_modeinfo modes[kMaxDrmObjects]{};
    uint32_t encoders[kMaxDrmObjects]{};
    target.modes_ptr = reinterpret_cast<uintptr_t>(modes);
    target.encoders_ptr = reinterpret_cast<uintptr_t>(encoders);
    target.count_props = 0;
    if (ioctlDrm(fd, DRM_IOCTL_MODE_GETCONNECTOR, &target) != 0) {
        return false;
    }

    uint32_t chosenCrtc = 0;
    for (unsigned i = 0; i < target.count_encoders && !chosenCrtc; ++i) {
        struct drm_mode_get_encoder enc{};
        if (!getEncoder(fd, encoders[i], &enc)) continue;
        for (unsigned c = 0; c < res.count_crtcs; ++c) {
            if (!(enc.possible_crtcs & (1u << c))) continue;
            if (crtcs[c] == primaryCrtc) continue;
            chosenCrtc = crtcs[c];
            break;
        }
    }
    if (!chosenCrtc) return false;

    struct drm_mode_modeinfo chosenMode = modes[0];
    for (unsigned i = 0; i < target.count_modes; ++i) {
        if (modes[i].type & (1u << 3)) {
            chosenMode = modes[i];
            break;
        }
    }

    gDrm.saved = {};
    gDrm.saved.crtc_id = chosenCrtc;
    ioctlDrm(fd, DRM_IOCTL_MODE_GETCRTC, &gDrm.saved);
    gDrm.connector = targetId;
    gDrm.restore_connector = targetId;

    std::memset(outCrtc, 0, sizeof(*outCrtc));
    outCrtc->crtc_id = chosenCrtc;
    outCrtc->set_connectors_ptr = reinterpret_cast<uintptr_t>(&gDrm.connector);
    outCrtc->count_connectors = 1;
    outCrtc->mode = chosenMode;
    outCrtc->mode_valid = 1;

    std::fprintf(stderr, "[RGDS] Secondary DRM selected: primary_con=%u primary_crtc=%u -> top_con=%u (type=%u id=%u) crtc=%u mode=%ux%u\n",
        primaryConId, primaryCrtc, targetId, target.connector_type, target.connector_type_id,
        chosenCrtc, chosenMode.hdisplay, chosenMode.vdisplay);
    return true;
}

void releaseDrm()
{
    if (gDrm.fd < 0) return;
    if (gDrm.active && gDrm.saved.crtc_id) {
        struct drm_mode_crtc restore = gDrm.saved;
        if (restore.fb_id && restore.mode_valid) {
            restore.set_connectors_ptr = reinterpret_cast<uintptr_t>(&gDrm.restore_connector);
            restore.count_connectors = 1;
        } else {
            restore.set_connectors_ptr = 0;
            restore.count_connectors = 0;
        }
        ioctlDrm(gDrm.fd, DRM_IOCTL_MODE_SETCRTC, &restore);
    }
    destroyBuffer(gDrm.fd, gDrm.back);
    destroyBuffer(gDrm.fd, gDrm.front);
    close(gDrm.fd);
    gDrm.fd = -1;
    gDrm.active = 0;
}

bool presentDrmBuffer(const uint32_t* src, unsigned srcW, unsigned srcH)
{
    if (gDrm.fd < 0 || !src || !srcW || !srcH || srcW > 2048 || srcH > 2048) return false;
    updateScale(srcW, srcH);

    unsigned w = gDrm.back.dumb.width;
    unsigned h = gDrm.back.dumb.height;
    bool transposed = (gDrm.rotation == 90 || gDrm.rotation == 270);

    if (gDrm.rotation == 0 && srcW == w && srcH == h) {
        unsigned rowBytes = w * 4;
        for (unsigned y = 0; y < h; ++y) {
            uint8_t* dstRow = reinterpret_cast<uint8_t*>(gDrm.back.pixels) + y * gDrm.back.dumb.pitch;
            std::memcpy(dstRow, src + y * srcW, rowBytes);
        }
    } else {
        uint32_t line[2048];
        unsigned prevY = ~0u;
        for (unsigned y = 0; y < h; ++y) {
            uint32_t* row = reinterpret_cast<uint32_t*>(
                reinterpret_cast<uint8_t*>(gDrm.back.pixels) + y * gDrm.back.dumb.pitch);
            unsigned idx = gDrm.y_index[y];
            if (idx != prevY) {
                prevY = idx;
                if (transposed) {
                    for (unsigned x = 0; x < w; ++x) line[x] = src[gDrm.x_index[x] * srcW + idx];
                } else {
                    const uint32_t* scan = src + idx * srcW;
                    for (unsigned x = 0; x < w; ++x) line[x] = scan[gDrm.x_index[x]];
                }
            }
            std::memcpy(row, line, w * 4);
        }
    }

#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#endif

    struct drm_clip_rect clip{};
    clip.x1 = 0;
    clip.y1 = 0;
    clip.x2 = static_cast<unsigned short>(w);
    clip.y2 = static_cast<unsigned short>(h);
    struct drm_mode_fb_dirty_cmd dirty{};
    dirty.fb_id = gDrm.back.fb;
    dirty.num_clips = 1;
    dirty.clips_ptr = reinterpret_cast<uintptr_t>(&clip);
    ioctlDrm(gDrm.fd, DRM_IOCTL_MODE_DIRTYFB, &dirty);

    gDrm.output.fb_id = gDrm.back.fb;
    if (ioctlDrm(gDrm.fd, DRM_IOCTL_MODE_SETCRTC, &gDrm.output) != 0) {
        return false;
    }
    std::swap(gDrm.front, gDrm.back);
    gDrm.active = 1;
    return true;
}

void presenterLoop()
{
    std::vector<uint32_t> localBuf;
    while (true) {
        int w = 0, h = 0;
        {
            std::unique_lock<std::mutex> lock(gDrm.mutex);
            gDrm.cv.wait(lock, [] { return !gDrm.running || gDrm.hasPending; });
            if (!gDrm.running) break;
            localBuf.swap(gDrm.pendingPixels);
            w = gDrm.pendingW;
            h = gDrm.pendingH;
            gDrm.hasPending = false;
        }
        if (!localBuf.empty() && w > 0 && h > 0) {
            for (int attempt = 0; attempt < 3; ++attempt) {
                if (presentDrmBuffer(localBuf.data(), static_cast<unsigned>(w), static_cast<unsigned>(h))) {
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(30));
            }
        }
    }
}

bool openDrmSecondary()
{
    if (gDrm.fd >= 0) return true;
    int rot = 0;
    if (const char* v = std::getenv("RGDS_TOP_ROTATION")) rot = std::atoi(v);

    DIR* dir = opendir("/proc/self/fd");
    if (!dir) return false;

    int foundFd = -1;
    struct dirent* ent;
    while ((ent = readdir(dir)) != nullptr) {
        if (ent->d_name[0] < '0' || ent->d_name[0] > '9') continue;
        int candidate = std::atoi(ent->d_name);
        char linkPath[64];
        char target[128];
        std::snprintf(linkPath, sizeof(linkPath), "/proc/self/fd/%d", candidate);
        ssize_t n = readlink(linkPath, target, sizeof(target) - 1);
        if (n <= 0) continue;
        target[n] = '\0';
        if (std::strncmp(target, "/dev/dri/card", 13) != 0) continue;

        int dupFd = fcntl(candidate, F_DUPFD_CLOEXEC, 3);
        if (dupFd < 0) continue;

        struct drm_mode_crtc crtc{};
        if (selectSecondaryScreen(dupFd, &crtc)) {
            foundFd = dupFd;
            gDrm.fd = dupFd;
            gDrm.rotation = rot;
            gDrm.src_w = 0;
            gDrm.src_h = 0;
            gDrm.output = crtc;
            break;
        }
        close(dupFd);
    }
    closedir(dir);

    if (foundFd < 0) return false;

    if (!allocateBuffer(gDrm.fd, gDrm.output, gDrm.front) ||
        !allocateBuffer(gDrm.fd, gDrm.output, gDrm.back)) {
        releaseDrm();
        return false;
    }

    gDrm.running = true;
    gDrm.thread = std::thread(presenterLoop);
    std::atexit(rgds_dualscreen_shutdown);
    return true;
}

void submitTopCanvas()
{
    if (gDrm.fd < 0 || !gDrm.running) return;
    {
        std::lock_guard<std::mutex> lock(gDrm.mutex);
        gDrm.pendingPixels = gTopCanvas;
        gDrm.pendingW = kTopW;
        gDrm.pendingH = kTopH;
        gDrm.hasPending = true;
    }
    gDrm.cv.notify_one();
}

#endif // !_WIN32

// --- Authentic Fallout 1 Pip-Boy 2000 Top Screen Renderer (640x480 8-bit) ---
uint32_t hashCombine(uint32_t h, uint32_t v)
{
    h ^= v;
    h *= 16777619u;
    return h;
}

static std::unordered_map<int, bool> gScriptDialogCache;

static bool scriptHasInteractiveDialog(Object* obj)
{
    if (obj == nullptr || obj->sid == -1 || !obj_action_can_talk_to(obj)) {
        return false;
    }
    Script* script = nullptr;
    if (scr_ptr(obj->sid, &script) == -1 || script == nullptr) {
        return false;
    }
    auto it = gScriptDialogCache.find(script->scr_script_idx);
    if (it != gScriptDialogCache.end()) {
        return it->second;
    }
    Program* prog = script->program;
    if (prog == nullptr || prog->data == nullptr || prog->dataSize <= 46 || prog->staticStrings == nullptr) {
        return false;
    }
    const unsigned char* sStr = prog->staticStrings;
    if (sStr < prog->data || sStr + 4 > prog->data + prog->dataSize) {
        return false;
    }
    uint32_t strLen = (static_cast<uint32_t>(sStr[0]) << 24)
        | (static_cast<uint32_t>(sStr[1]) << 16)
        | (static_cast<uint32_t>(sStr[2]) << 8)
        | static_cast<uint32_t>(sStr[3]);
    size_t codeStart = static_cast<size_t>((sStr - prog->data) + 4) + strLen;
    if (codeStart < 42 || codeStart >= static_cast<size_t>(prog->dataSize)) {
        codeStart = 42;
    }
    bool hasStartGdialog = false;
    bool hasOption = false;
    for (size_t i = codeStart; i + 1 < static_cast<size_t>(prog->dataSize); i += 2) {
        uint16_t op = (static_cast<uint16_t>(prog->data[i]) << 8) | prog->data[i + 1];
        if (op == 0x80DE || op == 0x811C) {
            hasStartGdialog = true;
        } else if (op == 0x8121 || op == 0x811F || op == 0x8053) {
            hasOption = true;
        }
        if (hasStartGdialog && hasOption) {
            break;
        }
    }
    bool interactive = hasStartGdialog && hasOption;
    gScriptDialogCache[script->scr_script_idx] = interactive;
    return interactive;
}

void renderTopInfoPanel()
{
    updateBrightPalette();
    if (!gHasBrightPalette) return;

    ensureAssetsLoaded();
    if (interfaceWindow == -1) return;

    bool inGame = main_is_in_game() && !in_main_menu && !moviePlaying() && obj_dude != nullptr && obj_dude->tile >= 0 && display_win != -1;
    bool combat = inGame && isInCombat();

    int month = 12, day = 5, year = 2161, hour = 800;
    int dudeTile = -1;
    int mapIdx = -1;
    int elev = 0;
    uint32_t seenCount = 0;
    int hp = inGame ? critter_get_hits(obj_dude) : 0;
    int maxHp = inGame ? stat_level(obj_dude, STAT_MAXIMUM_HIT_POINTS) : 0;
    int ac = inGame ? stat_level(obj_dude, STAT_ARMOR_CLASS) : 0;
    int ap = inGame ? stat_level(obj_dude, STAT_MAXIMUM_ACTION_POINTS) : 0;
    int currentAp = combat ? obj_dude->data.critter.combat.ap : ap;
    int freeMove = combat ? combat_free_move : 0;

    if (inGame) {
        dudeTile = obj_dude->tile;
        mapIdx = map_get_index_number();
        elev = map_elevation;
        if (gScannerActive && (mapIdx != gScannerMapIdx || elev != gScannerElev)) {
            gScannerActive = false;
        }
        game_time_date(&month, &day, &year);
        hour = game_time_hour();
        obj_process_seen();
        obj_for_each_at(elev, [](Object* obj, void* ctx) {
            if (obj->tile != -1 && (obj->flags & OBJECT_SEEN) != 0) {
                ++(*static_cast<uint32_t*>(ctx));
            }
        }, &seenCount);
    } else {
        gScannerActive = false;
    }

    uint32_t h = 2166136261u;
    h = hashCombine(h, inGame ? 1u : 0u);
    h = hashCombine(h, combat ? 1u : 0u);
    h = hashCombine(h, gScannerActive ? 1u : 0u);
    h = hashCombine(h, static_cast<uint32_t>(dudeTile));
    h = hashCombine(h, static_cast<uint32_t>(mapIdx + 10));
    h = hashCombine(h, static_cast<uint32_t>(elev));
    h = hashCombine(h, seenCount);
    for (int value : {hp, maxHp, ac, ap, currentAp, freeMove, year}) {
        h = hashCombine(h, static_cast<uint32_t>(value));
    }
    h = hashCombine(h, static_cast<uint32_t>(hour + day * 2500 + month * 80000));
    {
        std::lock_guard<std::mutex> lock(gLogMutex);
        h = hashCombine(h, gLogSeq);
    }

    if (h == gLastStateHash) return;
    gLastStateHash = h;

    uint8_t* dst = gTopBuf8.data();
    uint8_t steel = colorTable[6342];
    std::fill(gTopBuf8.begin(), gTopBuf8.end(), inGame ? steel : colorTable[0]);
    if (inGame && gFrmMetal.loaded && gFrmMetal.width >= 174 && gFrmMetal.height >= 56) {
        // Tile the worn metal from inside the weapon panel, clear of its borders.
        for (int y = 0; y < kTopH; ++y) {
            int ty = std::abs(y % 90 - 45);
            for (int x = 0; x < kTopW; ++x) {
                int tx = std::abs(x % 316 - 158);
                dst[y * kTopW + x] = gFrmMetal.pixels[(10 + ty) * gFrmMetal.width + 14 + tx];
            }
        }
    }

    int oldFont = text_curr();
    text_font(101);
    int fontH = text_height();
    if (fontH < 8) fontH = 10;

    uint8_t colGreenBright = colorTable[992];   // Fallout terminal green
    uint8_t colGreenDim    = colorTable[480];   // Dim CRT green
    uint8_t colAmber       = colorTable[32328]; // Classic Fallout amber/yellow
    uint8_t colRed         = colorTable[31744]; // Classic Fallout red
    uint8_t colCrtBg       = colorTable[0];     // Deep CRT black

    uint8_t steelHi = colorTable[14798];
    uint8_t steelDark = colorTable[2114];
    auto inset = [&](int x, int y, int w, int h) {
        drawBevel8(dst, kTopW, kTopW, kTopH, x - 3, y - 3, w + 6, h + 6, steelHi, steelDark);
        fillRect8(dst, kTopW, kTopW, kTopH, x, y, w, h, colCrtBg);
        drawBevel8(dst, kTopW, kTopW, kTopH, x - 1, y - 1, w + 2, h + 2, steelDark, steelHi);
    };
    if (inGame) {
        drawBevel8(dst, kTopW, kTopW, kTopH, 4, 4, kTopW - 8, kTopH - 8, steelHi, steelDark);
        inset(18, kStatusY, 128, kStatusH);
        inset(158, kStatusY, 98, kStatusH);
        inset(268, kStatusY, 159, kStatusH);
        inset(439, kStatusY, 183, kStatusH);
        // Double the original bitmap glyphs without smoothing the phosphor edges.
        auto dialText = [&](int x, int maxWidth, int y, const char* text, uint8_t color, int align) {
            int w = std::min(maxWidth / 2, text_width(text));
            if (w == 0) return;
            int glyphHeight = text_height();
            if (glyphHeight <= 0) return;
            std::vector<uint8_t> glyphs(w * glyphHeight, 0);
            text_to_buf(glyphs.data(), text, w, w, color);
            int left = align == 2 ? x + maxWidth - 2 * w : (align == 1 ? x + (maxWidth - 2 * w) / 2 : x);
            for (int row = 0; row < glyphHeight; ++row) {
                for (int col = 0; col < w; ++col) {
                    uint8_t ink = glyphs[row * w + col];
                    if (ink == 0) continue;
                    auto* pixel = dst + (y + 2 * row) * kTopW + left + 2 * col;
                    pixel[0] = pixel[1] = pixel[kTopW] = pixel[kTopW + 1] = ink;
                }
            }
        };
        auto instrument = [&](int x, int w, const char* label, const char* value, uint8_t color) {
            dialText(x, w, kStatusY + 6, label, colGreenBright, 0);
            dialText(x, w, kStatusY + 30, value, color, 0);
        };
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%d / %d", hp, maxHp);
        instrument(29, 112, "HP", buf, hp <= maxHp / 4 ? colRed : colAmber);
        std::snprintf(buf, sizeof(buf), "%d", ac);
        instrument(170, 75, "AC", buf, colAmber);
        if (freeMove > 0) {
            std::snprintf(buf, sizeof(buf), "%d / %d +%d", currentAp, ap, freeMove);
        } else {
            std::snprintf(buf, sizeof(buf), "%d / %d", currentAp, ap);
        }
        instrument(278, 140, "AP", buf, combat && ap > 0 && currentAp == 0 ? colRed : colAmber);
        int dots = std::clamp(std::max(ap, currentAp + freeMove), 0, 10);
        for (int i = 0; i < dots; ++i) {
            auto& lamp = i < currentAp ? gApGreen : i < currentAp + freeMove ? gApYellow : gApRed;
            int x = 278 + 10 * i;
            int y = kStatusY + 55;
            if (lamp.loaded && lamp.width >= 5 && lamp.height >= 5) {
                trans_buf_to_buf(lamp.pixels.data(), 5, 5, lamp.width, dst + y * kTopW + x, kTopW);
            }
        }
        std::snprintf(buf, sizeof(buf), "%02d.%02d.%04d", day, month, year);
        char time[8];
        std::snprintf(time, sizeof(time), "%02d:%02d", hour / 100, hour % 100);
        dialText(449, 163, kStatusY + 6, buf, colGreenBright, 2);
        dialText(449, 163, kStatusY + 30, time, colAmber, 2);
        inset(kMapX, kMapY, kMapW, kMapH);

        // Subtle Fallout CRT scanline/grid dots (very dark green)
        uint8_t colGrid = colorTable[160];
        for (int gx = kMapX + 36; gx < kMapX + kMapW - 4; gx += 36) {
            for (int gy = kMapY + 26; gy < kMapY + kMapH - 4; gy += 4) {
                dst[gy * kTopW + gx] = colGrid;
            }
        }
        for (int gy = kMapY + 36; gy < kMapY + kMapH - 4; gy += 36) {
            for (int gx = kMapX + 4; gx < kMapX + kMapW - 4; gx += 4) {
                dst[gy * kTopW + gx] = colGrid;
            }
        }

        // Map title at top of CRT in real Fallout font 101
        char title[96] = "MAP";
        if (mapIdx != -1) {
            const char* area = map_get_short_name(mapIdx);
            const char* lvl = map_get_elev_idx(mapIdx, elev);
            if (area && lvl && lvl[0]) {
                std::snprintf(title, sizeof(title), "%s - %s", area, lvl);
            } else if (area) {
                std::snprintf(title, sizeof(title), "%s", area);
            }
        }
        text_to_buf(dst + (kMapY + 6) * kTopW + (kMapX + 8), title, kMapW - 16, kTopW, combat ? colRed : colAmber);
        const uint8_t colTalkNpc = colorTable[(31 << 10) | (30 << 5) | 4];
        const uint8_t colTalkCore = colorTable[32767];
        const uint8_t colCritterMuted = colorTable[(22 << 10) | (10 << 5) | 2];
        {
            const char* npcLabel = "NPC";
            int nw = text_width(npcLabel);
            int rightEdge = kMapX + kMapW - 8;
            if (gScannerActive) {
                const char* scanLabel = "SCAN";
                int sw = text_width(scanLabel);
                text_to_buf(dst + (kMapY + 6) * kTopW + (rightEdge - sw), scanLabel, sw + 2, kTopW, colRed);
                rightEdge -= sw + 10;
            }
            text_to_buf(dst + (kMapY + 6) * kTopW + (rightEdge - nw), npcLabel, nw + 2, kTopW, colTalkNpc);
            int dotX = rightEdge - nw - 8;
            int dotY = kMapY + 6 + (fontH - 5) / 2;
            fillRect8(dst, kTopW, kTopW, kTopH, dotX + 1, dotY, 3, 5, colTalkNpc);
            fillRect8(dst, kTopW, kTopW, kTopH, dotX, dotY + 1, 5, 3, colTalkNpc);
            dst[(dotY + 2) * kTopW + (dotX + 2)] = colTalkCore;
        }
        fillRect8(dst, kTopW, kTopW, kTopH, kMapX + 6, kMapY + 6 + fontH + 3, kMapW - 12, 1, colGreenDim);

        // Live automap, using the map exploration flags maintained by the engine.
        if (dudeTile >= 0) {
            int dudeCol = dudeTile % 200;
            int dudeRow = dudeTile / 200;
            int mapTop = kMapY + fontH + 14;
            int mapH = kMapH - (fontH + 18);
            int centerX = kMapX + kMapW / 2;
            int centerY = mapTop + mapH / 2;

            struct MapDrawCtx {
                uint8_t* dst;
                int x0, y0, x1, y1;
                int centerX, centerY;
                int dudeCol, dudeRow;
                int pass;
                bool scanner;
                uint8_t colWall, colScenery, colExit, colCritter, colTalkNpc, colTalkCore, colDude;
            };
            MapDrawCtx mctx{
                dst,
                kMapX + 4, mapTop, kMapX + kMapW - 6, mapTop + mapH - 4,
                centerX, centerY, dudeCol, dudeRow, 0,
                gScannerActive,
                colGreenBright, colGreenDim, colAmber, gScannerActive ? colRed : colCritterMuted, colTalkNpc, colTalkCore, colRed
            };

            for (int pass = 0; pass < 4; ++pass) {
                mctx.pass = pass;
                obj_for_each_at(elev, [](Object* obj, void* rawCtx) {
                    const MapDrawCtx* c = static_cast<const MapDrawCtx*>(rawCtx);
                    if (obj->tile == -1) return;
                    int objType = FID_TYPE(obj->fid);
                    bool isDude = (obj == obj_dude);
                    bool isLiveCritter = (objType == OBJ_TYPE_CRITTER &&
                                          (obj->flags & OBJECT_HIDDEN) == 0 &&
                                          (obj->data.critter.combat.results & DAM_DEAD) == 0);
                    bool isTalkNpc = isLiveCritter && !isDude && scriptHasInteractiveDialog(obj);
                    if (!isDude && !(c->scanner && isLiveCritter) && (obj->flags & OBJECT_SEEN) == 0) return;

                    uint8_t col = 0;
                    if (c->pass == 0) {
                        if (objType == OBJ_TYPE_SCENERY && obj->pid != PROTO_ID_0x2000158) {
                            col = c->colScenery;
                        }
                    } else if (c->pass == 1) {
                        if (obj->pid == PROTO_ID_0x2000031) {
                            col = c->colExit;
                        } else if (objType == OBJ_TYPE_WALL) {
                            col = c->colWall;
                        }
                    } else if (c->pass == 2) {
                        if (isLiveCritter && !isDude && !isTalkNpc) {
                            col = c->colCritter;
                        }
                    } else {
                        if (isDude) {
                            col = c->colDude;
                        } else if (isTalkNpc) {
                            col = c->colTalkNpc;
                        }
                    }
                    if (!col) return;

                    int tc = obj->tile % 200;
                    int tr = obj->tile / 200;
                    int pxX = c->centerX + (c->dudeCol - tc) * 3;
                    int pxY = c->centerY + (tr - c->dudeRow) * 3;
                    if (pxX < c->x0 || pxX >= c->x1 - 3 || pxY < c->y0 || pxY >= c->y1 - 3) return;

                    if (isDude) {
                        fillRect8(c->dst, kTopW, kTopW, kTopH, pxX - 2, pxY, 7, 3, c->colDude);
                        fillRect8(c->dst, kTopW, kTopW, kTopH, pxX, pxY - 2, 3, 7, c->colDude);
                    } else if (c->pass == 3 && isTalkNpc) {
                        fillRect8(c->dst, kTopW, kTopW, kTopH, pxX, pxY - 1, 3, 5, c->colTalkNpc);
                        fillRect8(c->dst, kTopW, kTopW, kTopH, pxX - 1, pxY, 5, 3, c->colTalkNpc);
                        c->dst[(pxY + 1) * kTopW + (pxX + 1)] = c->colTalkCore;
                    } else if (c->pass == 2) {
                        fillRect8(c->dst, kTopW, kTopW, kTopH, pxX, pxY, 3, 3, col);
                    } else {
                        fillRect8(c->dst, kTopW, kTopW, kTopH, pxX, pxY, 3, 2, col);
                    }
                }, &mctx);
            }
        }

        const int sx = 18, sy = kMapY, sw = 216, sh = kMapH;
        inset(sx, sy, sw, sh);
        text_to_buf(dst + (sy + 6) * kTopW + sx + 8, "LOG", sw - 16, kTopW, colAmber);
        fillRect8(dst, kTopW, kTopW, kTopH, sx + 6, sy + fontH + 9, sw - 12, 1, colGreenDim);

        // Measure wrapped log lines in the active Fallout font.
        std::vector<std::string> wrapped;
        const int textAreaW = sw - 10;
        {
            std::lock_guard<std::mutex> lock(gLogMutex);
            int start = (gLogHead - gLogCount + kLogCapacity) % kLogCapacity;
            for (int i = 0; i < gLogCount; ++i) {
                const std::string& raw = gLogLines[(start + i) % kLogCapacity];
                size_t pos = 0;
                while (pos < raw.size()) {
                    size_t end = pos;
                    size_t lastSpace = std::string::npos;
                    while (end < raw.size()) {
                        std::string sub = raw.substr(pos, end - pos + 1);
                        if (text_width(sub.c_str()) > textAreaW) break;
                        if (raw[end] == ' ') lastSpace = end;
                        ++end;
                    }
                    if (end == pos) {
                        end = pos + 1;
                    } else if (end < raw.size() && lastSpace != std::string::npos && lastSpace > pos) {
                        end = lastSpace;
                    }
                    wrapped.push_back(raw.substr(pos, end - pos));
                    pos = end;
                    while (pos < raw.size() && raw[pos] == ' ') ++pos;
                }
            }
        }

        int lineStep = fontH + 2;
        int logStartY = sy + fontH + 15;
        int maxLines = (sy + sh - logStartY - 5) / lineStep;
        int firstLine = static_cast<int>(wrapped.size()) > maxLines
            ? static_cast<int>(wrapped.size()) - maxLines
            : 0;
        int ty = logStartY;
        for (int i = firstLine; i < static_cast<int>(wrapped.size()); ++i) {
            bool recent = (i >= static_cast<int>(wrapped.size()) - 2);
            uint8_t col = recent ? colAmber : colGreenBright;
            text_to_buf(dst + ty * kTopW + (sx + 5), wrapped[i].c_str(), textAreaW, kTopW, col);
            ty += lineStep;
        }
    }

    text_font(oldFont);

    // Convert 8-bit canvas -> 32-bit XRGB8888 via Fallout's bright palette
    uint32_t* out32 = gTopCanvas.data();
    const int totalPx = kTopW * kTopH;
    for (int i = 0; i < totalPx; ++i) {
        out32[i] = gBrightPalette[dst[i]];
    }

#ifndef _WIN32
    submitTopCanvas();

#endif
}

void checkDiagnosticDumps(SDL_Surface* bottomRgbSurface)
{
#ifndef _WIN32
    if (access("/tmp/rgds-cmd", F_OK) == 0) {
        FILE* f = std::fopen("/tmp/rgds-cmd", "r");
        if (f) {
            char line[128];
            while (std::fgets(line, sizeof(line), f)) {
                int a = 0, b = 0;
                if (std::sscanf(line, "key %d", &a) == 1) {
                    GNW_add_input_buffer(a);
                } else if (std::sscanf(line, "click %d %d", &a, &b) == 2) {
                    gDiagnosticDown = true;
                    gDiagnosticX = a;
                    gDiagnosticY = b;
                } else if (std::strncmp(line, "release", 7) == 0 && gDiagnosticDown) {
                    gDiagnosticDown = false;
                    gTouchSamples.push_back({gDiagnosticX, gDiagnosticY, 0, RgdsTouchAction::None});
                }
            }
            std::fclose(f);
        }
        unlink("/tmp/rgds-cmd");
    }
    if (access("/tmp/rgds-dump-upper", F_OK) == 0) {
        unlink("/tmp/rgds-dump-upper");
        SDL_Surface* s = SDL_CreateRGBSurfaceFrom(
            gTopCanvas.data(), kTopW, kTopH, 32, kTopW * 4,
            0x00FF0000, 0x0000FF00, 0x000000FF, 0);
        if (s) {
            SDL_SaveBMP(s, "/tmp/rgds-upper.bmp");
            SDL_FreeSurface(s);
            std::fprintf(stderr, "[RGDS] Saved /tmp/rgds-upper.bmp\n");
        }
    }
    if (bottomRgbSurface && access("/tmp/rgds-dump-lower", F_OK) == 0) {
        unlink("/tmp/rgds-dump-lower");
        SDL_SaveBMP(bottomRgbSurface, "/tmp/rgds-lower.bmp");
        std::fprintf(stderr, "[RGDS] Saved /tmp/rgds-lower.bmp\n");
    }
#else
    (void)bottomRgbSurface;
#endif
}

} // namespace

void rgds_dualscreen_init()
{
#ifndef _WIN32
    if (gTopInitialized) return;
    if (openDrmSecondary()) {
        gTopInitialized = true;
        gLastStateHash = 0;
        renderTopInfoPanel();
        std::fprintf(stderr, "[RGDS] Dual-screen top info panel active!\n");
    }
#endif
}

void rgds_dualscreen_shutdown()
{
#ifndef _WIN32
    if (gDrm.running) {
        {
            std::lock_guard<std::mutex> lock(gDrm.mutex);
            gDrm.running = false;
        }
        gDrm.cv.notify_all();
        if (gDrm.thread.joinable()) {
            gDrm.thread.join();
        }
    }
    releaseDrm();
    gTopInitialized = false;
#endif
}

void rgds_top_push_log(const char* line)
{
    if (!line || !line[0]) return;
    std::lock_guard<std::mutex> lock(gLogMutex);
    const char* s = line;
    if (static_cast<unsigned char>(s[0]) == 0x95) {
        ++s;
    }
    while (*s == ' ') ++s;
    if (!*s) return;

    gLogLines[gLogHead] = std::string("\x95 ") + s;
    gLogHead = (gLogHead + 1) % kLogCapacity;
    if (gLogCount < kLogCapacity) ++gLogCount;
    ++gLogSeq;
}

void rgds_on_frame_present(SDL_Surface* bottomRgbSurface)
{
#ifndef _WIN32
    Uint32 now = SDL_GetTicks();
    if (!gTopInitialized && gInitAttempts < 8 && now >= gNextInitRetryMs) {
        ++gInitAttempts;
        gNextInitRetryMs = now + 500;
        rgds_dualscreen_init();
    }
    if (gTopInitialized && (now - gLastTopUpdateMs >= 100)) {
        gLastTopUpdateMs = now;
        renderTopInfoPanel();
    }
#endif

    checkDiagnosticDumps(bottomRgbSurface);
}

bool rgds_touch_handle_event(const SDL_Event* e)
{
    if (!std::getenv("RGDS_PRIMARY_DISPLAY")) return false;
    loadTouchEnv();
    float fx = e->tfinger.x;
    float fy = e->tfinger.y;
    if (gTouchSwapAxes) std::swap(fx, fy);
    if (gTouchFlipX) fx = 1.0f - fx;
    if (gTouchFlipY) fy = 1.0f - fy;
    int x = std::clamp(static_cast<int>(std::lround(fx * (screenGetWidth() - 1))), 0, screenGetWidth() - 1);
    int y = std::clamp(static_cast<int>(std::lround(fy * (screenGetHeight() - 1))), 0, screenGetHeight() - 1);
    SDL_FingerID finger = e->tfinger.fingerId;

    if (e->type == SDL_FINGERDOWN) {
        if (gGesture == Gesture::Idle && !gHasScrollFinger) {
            gPrimaryFinger = finger;
            gStartX = gFingerX = x;
            gStartY = gFingerY = y;
            gDownMs = e->tfinger.timestamp;
            gTouchWindow = win_get_top_win(x, y);
            bool world = !in_main_menu && display_win != -1 && gTouchWindow == display_win;
            gGesture = world ? Gesture::WorldPending : Gesture::UiPending;
        } else if (finger != gPrimaryFinger && !gHasScrollFinger) {
            gHasScrollFinger = true;
            gScrollFinger = finger;
            gScrollX = gFingerX;
            gScrollY = gFingerY;
            if (gGesture == Gesture::WorldPending || gGesture == Gesture::UiPending || gGesture == Gesture::Ignored) {
                gGesture = Gesture::Scroll;
            }
        }
        return true;
    }

    if (gHasScrollFinger && finger == gScrollFinger) {
        if (e->type == SDL_FINGERUP) {
            gHasScrollFinger = false;
            if (gGesture == Gesture::Scroll) gGesture = Gesture::Ignored;
        }
        return true;
    }
    if (gGesture == Gesture::Idle || finger != gPrimaryFinger) return true;

    gFingerX = x;
    gFingerY = y;
    int dx = x - gStartX;
    int dy = y - gStartY;
    int slop = (gGesture == Gesture::WorldPending) ? kWorldTouchSlop : kTouchSlop;
    bool moved = dx * dx + dy * dy > slop * slop;
    if (e->type == SDL_FINGERMOTION) {
        if (gGesture == Gesture::WorldPending && moved) {
            gGesture = Gesture::Ignored;
        } else if (gGesture == Gesture::UiPending && moved) {
            gGesture = Gesture::UiDrag;
            gTouchSamples.push_back({gStartX, gStartY, 0, RgdsTouchAction::None});
            gTouchSamples.push_back({gStartX, gStartY, MOUSE_STATE_LEFT_BUTTON_DOWN, RgdsTouchAction::UiDrag});
        } else if (gGesture == Gesture::Scroll) {
            if (std::abs(y - gScrollY) >= 12) {
                gTouchWheelY += y > gScrollY ? 1 : -1;
                gScrollY = y;
            }
            if (std::abs(x - gScrollX) >= 12) {
                gTouchWheelX += x < gScrollX ? 1 : -1;
                gScrollX = x;
            }
        }
    } else if (e->type == SDL_FINGERUP) {
        if ((gGesture == Gesture::WorldPending || gGesture == Gesture::UiPending) && !moved
            && e->tfinger.timestamp - gDownMs < kHoldMs) {
            int tapX = (win_get_top_win(x, y) == gTouchWindow) ? x : gStartX;
            int tapY = (win_get_top_win(x, y) == gTouchWindow) ? y : gStartY;
            if (win_get_top_win(tapX, tapY) == gTouchWindow) {
                queueClick(tapX, tapY, gGesture == Gesture::WorldPending ? RgdsTouchAction::WorldTap : RgdsTouchAction::UiTap);
            }
        } else if (gGesture == Gesture::UiDrag || gGesture == Gesture::Context) {
            auto action = gGesture == Gesture::UiDrag ? RgdsTouchAction::UiDrag : gHoldAction;
            gTouchSamples.push_back({x, y, MOUSE_STATE_LEFT_BUTTON_DOWN, action});
            gTouchSamples.push_back({x, y, 0, action});
        }
        gGesture = Gesture::Idle;
    }

    return true;
}

void rgds_touch_cancel()
{
    bool wasDown = gGesture == Gesture::UiDrag || gGesture == Gesture::Context;
    gTouchSamples.clear();
    if (wasDown) gTouchSamples.push_back({gFingerX, gFingerY, 0, RgdsTouchAction::Cancel});
    gGesture = Gesture::Idle;
    gHasScrollFinger = false;
    gTouchWheelX = gTouchWheelY = 0;
}

bool rgds_touch_get_mouse(int* outAbsX, int* outAbsY, int* outButtons, int* outWheelX, int* outWheelY)
{
    gTouchAction = RgdsTouchAction::None;
    *outWheelX = *outWheelY = 0;
    if ((gGesture == Gesture::WorldPending || gGesture == Gesture::UiPending)
        && SDL_GetTicks() - gDownMs >= kHoldMs) {
        if (win_get_top_win(gStartX, gStartY) == gTouchWindow) {
            gHoldAction = gGesture == Gesture::WorldPending ? RgdsTouchAction::WorldHold : RgdsTouchAction::UiHold;
            gGesture = Gesture::Context;
            gTouchSamples.push_back({gStartX, gStartY, 0, RgdsTouchAction::None});
            gTouchSamples.push_back({gStartX, gStartY, MOUSE_STATE_LEFT_BUTTON_DOWN, gHoldAction});
        } else {
            gGesture = Gesture::Ignored;
        }
    }

    TouchSample sample{gFingerX, gFingerY, 0, RgdsTouchAction::None};
    if (!gTouchSamples.empty()) {
        sample = gTouchSamples.front();
        gTouchSamples.pop_front();
    } else if (gTouchWheelX != 0 || gTouchWheelY != 0) {
        sample.x = gStartX;
        sample.y = gStartY;
        *outWheelX = gTouchWheelX;
        *outWheelY = gTouchWheelY;
        gTouchWheelX = gTouchWheelY = 0;
    } else if (gGesture == Gesture::Context) {
        sample.buttons = MOUSE_STATE_LEFT_BUTTON_DOWN;
        sample.world = gHoldAction;
    } else if (gGesture == Gesture::UiDrag) {
        sample.buttons = MOUSE_STATE_LEFT_BUTTON_DOWN;
        sample.world = RgdsTouchAction::UiDrag;
    } else if (gDiagnosticDown) {
        sample = {gDiagnosticX, gDiagnosticY, MOUSE_STATE_LEFT_BUTTON_DOWN, RgdsTouchAction::None};
    } else {
        return false;
    }
    gTouchAction = sample.world;
    *outAbsX = sample.x;
    *outAbsY = sample.y;
    *outButtons = sample.buttons;
    return true;
}

RgdsTouchAction rgds_touch_action()
{
    return gTouchAction;
}

bool rgds_touch_is_down()
{
    return gGesture != Gesture::Idle || !gTouchSamples.empty() || gTouchAction != RgdsTouchAction::None;
}

void rgds_top_trigger_scanner()
{
    if (obj_dude == nullptr) return;
    int mapIdx = map_get_index_number();
    int elev = map_elevation;

    Object* scanner = nullptr;
    Object* item1 = inven_left_hand(obj_dude);
    if (item1 != nullptr && item1->pid == PROTO_ID_MOTION_SENSOR) {
        scanner = item1;
    } else {
        Object* item2 = inven_right_hand(obj_dude);
        if (item2 != nullptr && item2->pid == PROTO_ID_MOTION_SENSOR) {
            scanner = item2;
        }
    }

    if (scanner != nullptr && item_m_curr_charges(scanner) > 0) {
        if (!gScannerActive || gScannerMapIdx != mapIdx || gScannerElev != elev) {
            item_m_dec_charges(scanner);
            gScannerActive = true;
            gScannerMapIdx = mapIdx;
            gScannerElev = elev;
        }
        gsound_play_sfx_file("ib1p1xx1");
        gLastStateHash = 0;
    } else {
        gsound_play_sfx_file("iisxxxx1");
        MessageListItem msg;
        // 17 = Motion sensor not installed, 18 = No charges remaining
        char* text = getmsg(&misc_message_file, &msg, scanner != nullptr ? 18 : 17);
        if (text != nullptr && text[0] != '\0') {
            display_print(text);
        }
    }
}

} // namespace fallout
