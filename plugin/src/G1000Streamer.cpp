// G1000Streamer.cpp
// Cross-platform (Windows & Linux) X-Plane 12 plugin to capture built-in G1000
// PFD & MFD textures asynchronously via OpenGL PBOs and stream MJPEG over TCP
// to a Raspberry Pi 4.
//
// Zero external dependencies beyond X-Plane 12 SDK (XPSDK400+), OS sockets/GL,
// and GDI+ (Windows) or public-domain stb_image_write.h (Linux / optional Win).
//
// Licensed under the Apache License, Version 2.0.

#if defined(_WIN32)
  #define WIN32_LEAN_AND_MEAN
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #include <windows.h>
  #ifndef G1000_USE_STB
    #include <objbase.h>
    #include <objidl.h>
    #include <gdiplus.h>
  #endif
  #include <GL/gl.h>
#else
  #include <arpa/inet.h>
  #include <dlfcn.h>
  #include <errno.h>
  #include <netinet/in.h>
  #include <netinet/tcp.h>
  #include <sys/socket.h>
  #include <sys/time.h>
  #include <unistd.h>
  #include <GL/gl.h>
  #include <GL/glx.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "XPLMDataAccess.h"
#include "XPLMDisplay.h"
#include "XPLMMenus.h"
#include "XPLMPlanes.h"
#include "XPLMPlugin.h"
#include "XPLMProcessing.h"
#include "XPLMUtilities.h"

#if defined(G1000_USE_STB)
  #define STBI_WRITE_NO_STDIO
  #define STB_IMAGE_WRITE_IMPLEMENTATION
  #if defined(__GNUC__) || defined(__clang__)
    #pragma GCC diagnostic push
    #pragma GCC diagnostic ignored "-Wmissing-field-initializers"
    #pragma GCC diagnostic ignored "-Wunused-function"
  #endif
  #include "stb_image_write.h"
  #if defined(__GNUC__) || defined(__clang__)
    #pragma GCC diagnostic pop
  #endif
#endif

// Cross-platform socket abstraction
#if defined(_WIN32)
  using SocketHandle = SOCKET;
  static constexpr SocketHandle kInvalidSocket = INVALID_SOCKET;
  static inline void closeSocketHandle(SocketHandle s) {
      if (s != INVALID_SOCKET) closesocket(s);
  }
  static inline void shutdownSocketHandle(SocketHandle s) {
      if (s != INVALID_SOCKET) shutdown(s, SD_BOTH);
  }
  static inline int sendFlags() { return 0; }
#else
  using SocketHandle = int;
  static constexpr SocketHandle kInvalidSocket = -1;
  static inline void closeSocketHandle(SocketHandle s) {
      if (s >= 0) close(s);
  }
  static inline void shutdownSocketHandle(SocketHandle s) {
      if (s >= 0) shutdown(s, SHUT_RDWR);
  }
  static inline int sendFlags() {
  #ifdef MSG_NOSIGNAL
      return MSG_NOSIGNAL;
  #else
      return 0;
  #endif
  }
#endif

// OpenGL PBO & state constants
#ifndef GL_BGRA_EXT
  #define GL_BGRA_EXT 0x80E1
#endif
#ifndef GL_PIXEL_PACK_BUFFER
  #define GL_PIXEL_PACK_BUFFER 0x88EB
#endif
#ifndef GL_PIXEL_PACK_BUFFER_BINDING
  #define GL_PIXEL_PACK_BUFFER_BINDING 0x88ED
#endif
#ifndef GL_STREAM_READ
  #define GL_STREAM_READ 0x88E1
#endif
#ifndef GL_READ_ONLY
  #define GL_READ_ONLY 0x88B8
#endif
#ifndef GL_FRAMEBUFFER_BINDING
  #define GL_FRAMEBUFFER_BINDING 0x8CA6
#endif
#ifndef GL_READ_FRAMEBUFFER
  #define GL_READ_FRAMEBUFFER 0x8CA8
#endif
#ifndef GL_DRAW_FRAMEBUFFER
  #define GL_DRAW_FRAMEBUFFER 0x8CA9
#endif
#ifndef GL_READ_FRAMEBUFFER_BINDING
  #define GL_READ_FRAMEBUFFER_BINDING 0x8CAA
#endif
#ifndef GL_FRAMEBUFFER_COMPLETE
  #define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#endif
#ifndef GL_COLOR_ATTACHMENT0
  #define GL_COLOR_ATTACHMENT0 0x8CE0
#endif
#ifndef GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME
  #define GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME 0x8CD1
#endif
#ifndef APIENTRY
  #define APIENTRY
#endif

typedef void (APIENTRY* PFNGLGENBUFFERSPROC_G)(GLsizei n, GLuint* buffers);
typedef void (APIENTRY* PFNGLDELETEBUFFERSPROC_G)(GLsizei n, const GLuint* buffers);
typedef void (APIENTRY* PFNGLBINDBUFFERPROC_G)(GLenum target, GLuint buffer);
typedef void (APIENTRY* PFNGLBUFFERDATAPROC_G)(GLenum target, std::ptrdiff_t size, const void* data, GLenum usage);
typedef void* (APIENTRY* PFNGLMAPBUFFERPROC_G)(GLenum target, GLenum access);
typedef GLboolean (APIENTRY* PFNGLUNMAPBUFFERPROC_G)(GLenum target);
typedef void (APIENTRY* PFNGLBINDFRAMEBUFFERPROC_G)(GLenum target, GLuint framebuffer);
typedef GLboolean (APIENTRY* PFNGLISFRAMEBUFFERPROC_G)(GLuint framebuffer);
typedef GLenum (APIENTRY* PFNGLCHECKFRAMEBUFFERSTATUSPROC_G)(GLenum target);
typedef void (APIENTRY* PFNGLGETFRAMEBUFFERATTACHMENTPARAMETERIVPROC_G)(GLenum target, GLenum attachment, GLenum pname, GLint* params);

static void* resolveGLProc(const char* name) {
#if defined(_WIN32)
    return reinterpret_cast<void*>(wglGetProcAddress(name));
#else
    void* p = reinterpret_cast<void*>(glXGetProcAddressARB(reinterpret_cast<const GLubyte*>(name)));
    if (!p) {
        p = dlsym(RTLD_DEFAULT, name);
    }
    return p;
#endif
}

static bool hasCurrentGLContext() {
#if defined(_WIN32)
    return wglGetCurrentContext() != nullptr;
#else
    return glXGetCurrentContext() != nullptr;
#endif
}

struct GLProcs {
    PFNGLGENBUFFERSPROC_G glGenBuffers = nullptr;
    PFNGLDELETEBUFFERSPROC_G glDeleteBuffers = nullptr;
    PFNGLBINDBUFFERPROC_G glBindBuffer = nullptr;
    PFNGLBUFFERDATAPROC_G glBufferData = nullptr;
    PFNGLMAPBUFFERPROC_G glMapBuffer = nullptr;
    PFNGLUNMAPBUFFERPROC_G glUnmapBuffer = nullptr;
    PFNGLBINDFRAMEBUFFERPROC_G glBindFramebuffer = nullptr;
    PFNGLISFRAMEBUFFERPROC_G glIsFramebuffer = nullptr;
    PFNGLCHECKFRAMEBUFFERSTATUSPROC_G glCheckFramebufferStatus = nullptr;
    PFNGLGETFRAMEBUFFERATTACHMENTPARAMETERIVPROC_G glGetFramebufferAttachmentParameteriv = nullptr;
    bool initialized = false;
    bool pboSupported = false;

    void init() {
        if (initialized) return;
        initialized = true;
        glGenBuffers = reinterpret_cast<PFNGLGENBUFFERSPROC_G>(resolveGLProc("glGenBuffers"));
        glDeleteBuffers = reinterpret_cast<PFNGLDELETEBUFFERSPROC_G>(resolveGLProc("glDeleteBuffers"));
        glBindBuffer = reinterpret_cast<PFNGLBINDBUFFERPROC_G>(resolveGLProc("glBindBuffer"));
        glBufferData = reinterpret_cast<PFNGLBUFFERDATAPROC_G>(resolveGLProc("glBufferData"));
        glMapBuffer = reinterpret_cast<PFNGLMAPBUFFERPROC_G>(resolveGLProc("glMapBuffer"));
        glUnmapBuffer = reinterpret_cast<PFNGLUNMAPBUFFERPROC_G>(resolveGLProc("glUnmapBuffer"));
        glBindFramebuffer = reinterpret_cast<PFNGLBINDFRAMEBUFFERPROC_G>(resolveGLProc("glBindFramebuffer"));
        glIsFramebuffer = reinterpret_cast<PFNGLISFRAMEBUFFERPROC_G>(resolveGLProc("glIsFramebuffer"));
        glCheckFramebufferStatus = reinterpret_cast<PFNGLCHECKFRAMEBUFFERSTATUSPROC_G>(resolveGLProc("glCheckFramebufferStatus"));
        glGetFramebufferAttachmentParameteriv = reinterpret_cast<PFNGLGETFRAMEBUFFERATTACHMENTPARAMETERIVPROC_G>(
            resolveGLProc("glGetFramebufferAttachmentParameteriv"));
        pboSupported = (glGenBuffers && glDeleteBuffers && glBindBuffer &&
                        glBufferData && glMapBuffer && glUnmapBuffer);
        XPLMDebugString(pboSupported
            ? "G1000Streamer: OpenGL PBO async readback enabled.\n"
            : "G1000Streamer: PBO unavailable, falling back to synchronous glReadPixels.\n");
    }
};

struct CropRect {
    int x = 0;
    int y = 0;
    int w = 0;
    int h = 0;
    bool enabled() const { return w > 0 && h > 0; }
};

enum class CaptureMode {
    Auto,
    Avionics,
    Panel
};

struct Config {
    std::string bindIp = "0.0.0.0";
    int pfdPort = 5001;
    int mfdPort = 5002;
    int targetFps = 25;
    int jpegQuality = 80;
    CropRect pfdCrop{};
    CropRect mfdCrop{};
    CaptureMode captureMode = CaptureMode::Auto;
    int panelRenderType = -1; // -1=auto (prefers 2 then 1), 0=2D, 1=3D non-lit, 2=3D lit
    CropRect pfdPanelRect{};
    CropRect mfdPanelRect{};
};

enum class PanelSlot : int {
    None = 0,
    EarlyRt1 = 1,
    EarlyRt2 = 2,
    LateRt1 = 3,
    LateRt2 = 4,
    WindowRt1 = 5,
    WindowRt2 = 6
};

struct PanelProbeSample {
    bool valid = false;
    GLint drawFbo = 0;
    GLint readFbo = 0;
    GLint texId = 0;
    GLint readBuf = 0;
    int r0 = 0; // (0,0) Laminar PFD raw
    int r1 = 0; // target PFD rect
    int r2 = 0; // target MFD rect
    int r3 = 0; // Y-flipped PFD rect check (1536,1280)
};

static GLProcs g_gl;
static Config g_config;
static std::mutex g_configMutex;

// Active runtime capture state (updated on plane load / config reload)
static std::atomic<bool> g_activePanelMode{false};
static std::atomic<int> g_activePanelRenderType{-1};
static std::atomic<int> g_lockedPanelSlot{0}; // PanelSlot
static std::atomic<int64_t> g_lastPanelFrameMs{0};
static XPLMDataRef g_drPanelRenderType = nullptr;
static std::mutex g_panelStateMutex;
static CropRect g_activePfdPanelRect{1536, 0, 1024, 768};
static CropRect g_activeMfdPanelRect{1536, 768, 1024, 768};
static std::string g_activeAircraftDesc = "(none)";
static std::string g_activeModeReason = "avionics";
static bool g_panelEarlyHooked = false;
static bool g_panelLateHooked = false;
static bool g_panelWindowHooked = false;
static XPLMFlightLoopID g_rehookFlightLoop = nullptr;
static int g_rehookPassRemaining = 0;

// Recorded panel FBOs per panel_render_type (1=3D non-lit, 2=3D lit)
static GLuint g_recordedPanelFbo[3] = {0, 0, 0};
static GLint g_recordedPanelVp[3][4] = {{0,0,0,0}, {0,0,0,0}, {0,0,0,0}};

// Lightweight once-per-second probe state (main X-Plane GL thread only)
static int64_t g_lastProbeMs = 0;
static int g_probeAttemptCount = 0;
static bool g_probeActiveThisFrame = false;
static PanelProbeSample g_probeSamples[7] = {};

static int64_t steadyNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

#if defined(_WIN32) && !defined(G1000_USE_STB)
static ULONG_PTR g_gdiplusToken = 0;
static CLSID g_jpegClsid = {};
static bool g_gdiplusReady = false;

static bool getEncoderClsid(const WCHAR* format, CLSID* pClsid) {
    UINT num = 0, size = 0;
    Gdiplus::GetImageEncodersSize(&num, &size);
    if (size == 0) return false;
    std::vector<BYTE> buffer(size);
    auto* pImageCodecInfo = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buffer.data());
    if (Gdiplus::GetImageEncoders(num, size, pImageCodecInfo) != Gdiplus::Ok) {
        return false;
    }
    for (UINT j = 0; j < num; ++j) {
        if (wcscmp(pImageCodecInfo[j].MimeType, format) == 0) {
            *pClsid = pImageCodecInfo[j].Clsid;
            return true;
        }
    }
    return false;
}
#endif

static std::string getConfigPath() {
    char pluginPath[1024] = {};
    XPLMGetPluginInfo(XPLMGetMyID(), nullptr, pluginPath, nullptr, nullptr);
    std::string path(pluginPath);
    size_t pos = path.find_last_of("\\/");
    std::string dir = (pos != std::string::npos) ? path.substr(0, pos + 1) : "";
    std::string iniPath = dir + "config.ini";

    std::ifstream probe(iniPath);
    if (probe.is_open()) return iniPath;

    if (pos != std::string::npos && pos > 0) {
        size_t parentPos = path.find_last_of("\\/", pos - 1);
        if (parentPos != std::string::npos) {
            std::string parentIni = path.substr(0, parentPos + 1) + "config.ini";
            std::ifstream probe2(parentIni);
            if (probe2.is_open()) return parentIni;
        }
    }
    return iniPath;
}

static CropRect parseCrop(const std::string& val) {
    CropRect r{};
    std::stringstream ss(val);
    std::string tok;
    int vals[4] = {0, 0, 0, 0};
    int idx = 0;
    while (idx < 4 && std::getline(ss, tok, ',')) {
        try {
            vals[idx] = std::max(0, std::stoi(tok));
        } catch (...) {
            return CropRect{};
        }
        ++idx;
    }
    if (idx == 4) {
        r.x = vals[0];
        r.y = vals[1];
        r.w = vals[2];
        r.h = vals[3];
    }
    return r;
}

static void loadConfig() {
    Config cfg;
    std::string iniPath = getConfigPath();
    std::ifstream file(iniPath);
    if (!file.is_open()) {
        XPLMDebugString("G1000Streamer: config.ini not found, using defaults (0.0.0.0:5001/5002, 25 FPS, Q80).\n");
        std::lock_guard<std::mutex> lk(g_configMutex);
        g_config = cfg;
        return;
    }

    auto trim = [](std::string& s) {
        size_t first = s.find_first_not_of(" \t\r\n");
        size_t last = s.find_last_not_of(" \t\r\n");
        s = (first == std::string::npos) ? "" : s.substr(first, last - first + 1);
    };

    std::string line;
    while (std::getline(file, line)) {
        trim(line);
        if (line.empty() || line[0] == '#' || line[0] == ';' || line[0] == '[') continue;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = line.substr(0, eq);
        std::string val = line.substr(eq + 1);
        trim(key);
        trim(val);
        try {
            if (key == "bind_ip" && !val.empty()) {
                cfg.bindIp = val;
            } else if (key == "pfd_port") {
                int p = std::stoi(val);
                if (p >= 1 && p <= 65535) cfg.pfdPort = p;
            } else if (key == "mfd_port") {
                int p = std::stoi(val);
                if (p >= 1 && p <= 65535) cfg.mfdPort = p;
            } else if (key == "target_fps") {
                cfg.targetFps = std::max(1, std::min(60, std::stoi(val)));
            } else if (key == "jpeg_quality") {
                cfg.jpegQuality = std::max(10, std::min(100, std::stoi(val)));
            } else if (key == "pfd_crop") {
                cfg.pfdCrop = parseCrop(val);
            } else if (key == "mfd_crop") {
                cfg.mfdCrop = parseCrop(val);
            } else if (key == "capture_mode") {
                std::string low = val;
                std::transform(low.begin(), low.end(), low.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (low == "panel") {
                    cfg.captureMode = CaptureMode::Panel;
                } else if (low == "avionics") {
                    cfg.captureMode = CaptureMode::Avionics;
                } else {
                    cfg.captureMode = CaptureMode::Auto;
                }
            } else if (key == "pfd_panel_rect") {
                cfg.pfdPanelRect = parseCrop(val);
            } else if (key == "mfd_panel_rect") {
                cfg.mfdPanelRect = parseCrop(val);
            } else if (key == "panel_render_type") {
                int rt = std::stoi(val);
                if (rt >= -1 && rt <= 2) cfg.panelRenderType = rt;
            }
        } catch (...) {
            XPLMDebugString(("G1000Streamer: Ignoring invalid config value for '" + key + "'\n").c_str());
        }
    }

    if (cfg.pfdPort == cfg.mfdPort) {
        XPLMDebugString("G1000Streamer: pfd_port and mfd_port cannot match; reverting mfd_port to pfd_port+1.\n");
        cfg.mfdPort = (cfg.pfdPort < 65535) ? (cfg.pfdPort + 1) : 5002;
    }

    {
        std::lock_guard<std::mutex> lk(g_configMutex);
        g_config = cfg;
    }

    std::ostringstream oss;
    const char* modeStr = (cfg.captureMode == CaptureMode::Panel) ? "panel"
                        : (cfg.captureMode == CaptureMode::Avionics) ? "avionics" : "auto";
    oss << "G1000Streamer: Loaded config (" << iniPath << ") - Bind:" << cfg.bindIp
        << " PFD:" << cfg.pfdPort << " MFD:" << cfg.mfdPort
        << " FPS:" << cfg.targetFps << " Q:" << cfg.jpegQuality
        << " Mode:" << modeStr << " PanelRenderType:" << cfg.panelRenderType << "\n";
    XPLMDebugString(oss.str().c_str());
}

// Strip // single-line comments and extract "position": [x, y, w, h] inside a
// named top-level section ("pfd" or "mfd") of an Aerobask config/g1000.json.
static bool extractJsonSectionPosition(const std::string& jsonText, const char* sectionKey, CropRect& outRect) {
    std::string needle = std::string("\"") + sectionKey + "\"";
    size_t secPos = jsonText.find(needle);
    if (secPos == std::string::npos) return false;

    size_t braceStart = jsonText.find('{', secPos + needle.size());
    if (braceStart == std::string::npos) return false;

    // Limit search to this section's matching closing brace
    int depth = 0;
    size_t braceEnd = braceStart;
    for (; braceEnd < jsonText.size(); ++braceEnd) {
        if (jsonText[braceEnd] == '{') ++depth;
        else if (jsonText[braceEnd] == '}') {
            --depth;
            if (depth == 0) break;
        }
    }
    if (depth != 0) return false;

    std::string block = jsonText.substr(braceStart, braceEnd - braceStart + 1);
    size_t posKey = block.find("\"position\"");
    if (posKey == std::string::npos) return false;
    size_t arrStart = block.find('[', posKey);
    size_t arrEnd = (arrStart != std::string::npos) ? block.find(']', arrStart) : std::string::npos;
    if (arrStart == std::string::npos || arrEnd == std::string::npos) return false;

    std::string inner = block.substr(arrStart + 1, arrEnd - arrStart - 1);
    CropRect parsed = parseCrop(inner);
    if (!parsed.enabled()) return false;
    outRect = parsed;
    return true;
}

static bool detectAerobaskG1000Json(std::string& outAcfName, CropRect& outPfd, CropRect& outMfd) {
    char acfName[256] = {};
    char acfPath[512] = {};
    XPLMGetNthAircraftModel(0, acfName, acfPath);
    outAcfName = acfName;
    std::string fullPath(acfPath);
    if (fullPath.empty()) return false;

    size_t slash = fullPath.find_last_of("\\/");
    if (slash == std::string::npos) return false;
    std::string acfDir = fullPath.substr(0, slash + 1);

    std::string jsonPath = acfDir + "config/g1000.json";
    std::ifstream jf(jsonPath);
    if (!jf.is_open()) {
        jsonPath = acfDir + "config\\g1000.json";
        jf.open(jsonPath);
    }
    if (!jf.is_open()) return false;

    std::ostringstream cleaned;
    std::string line;
    while (std::getline(jf, line)) {
        size_t cmt = line.find("//");
        if (cmt != std::string::npos) line.erase(cmt);
        cleaned << line << '\n';
    }
    std::string content = cleaned.str();

    CropRect pfd{};
    CropRect mfd{};
    bool hasPfd = extractJsonSectionPosition(content, "pfd", pfd);
    bool hasMfd = extractJsonSectionPosition(content, "mfd", mfd);
    if (!hasPfd && !hasMfd) return false;

    outPfd = hasPfd ? pfd : CropRect{1536, 0, 1024, 768};
    outMfd = hasMfd ? mfd : CropRect{1536, 768, 1024, 768};
    return true;
}

static bool sendAll(SocketHandle s, const char* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
#if defined(_WIN32)
        int n = send(s, data + sent, static_cast<int>(len - sent), sendFlags());
#else
        ssize_t n = send(s, data + sent, len - sent, sendFlags());
#endif
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

static void configureClientSocket(SocketHandle client) {
    int nodelay = 1;
    setsockopt(client, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));

    int keepalive = 1;
    setsockopt(client, SOL_SOCKET, SO_KEEPALIVE, reinterpret_cast<const char*>(&keepalive), sizeof(keepalive));

#if defined(_WIN32)
    DWORD sndTimeoutMs = 2000;
    setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&sndTimeoutMs), sizeof(sndTimeoutMs));
#else
    timeval tv{};
    tv.tv_sec = 2;
    tv.tv_usec = 0;
    setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
#endif
}

struct GLPackStateGuard {
    GLint prevPbo = 0;
    GLint prevAlign = 4;
    GLint prevRowLen = 0;
    GLint prevSkipRows = 0;
    GLint prevSkipPixels = 0;
    GLint prevSwapBytes = 0;
    bool hasPbo = false;

    explicit GLPackStateGuard(bool pboSupported) : hasPbo(pboSupported) {
        if (hasPbo) {
            glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &prevPbo);
            if (g_gl.glBindBuffer) g_gl.glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        }
        glGetIntegerv(GL_PACK_ALIGNMENT, &prevAlign);
        glGetIntegerv(GL_PACK_ROW_LENGTH, &prevRowLen);
        glGetIntegerv(GL_PACK_SKIP_ROWS, &prevSkipRows);
        glGetIntegerv(GL_PACK_SKIP_PIXELS, &prevSkipPixels);
        glGetIntegerv(GL_PACK_SWAP_BYTES, &prevSwapBytes);

        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glPixelStorei(GL_PACK_ROW_LENGTH, 0);
        glPixelStorei(GL_PACK_SKIP_ROWS, 0);
        glPixelStorei(GL_PACK_SKIP_PIXELS, 0);
        glPixelStorei(GL_PACK_SWAP_BYTES, GL_FALSE);
    }

    ~GLPackStateGuard() {
        if (hasPbo && g_gl.glBindBuffer) {
            g_gl.glBindBuffer(GL_PIXEL_PACK_BUFFER, static_cast<GLuint>(prevPbo));
        }
        glPixelStorei(GL_PACK_ALIGNMENT, prevAlign);
        glPixelStorei(GL_PACK_ROW_LENGTH, prevRowLen);
        glPixelStorei(GL_PACK_SKIP_ROWS, prevSkipRows);
        glPixelStorei(GL_PACK_SKIP_PIXELS, prevSkipPixels);
        glPixelStorei(GL_PACK_SWAP_BYTES, prevSwapBytes);
    }
};

struct GLReadFboGuard {
    GLint prevReadFbo = 0;
    GLint prevReadBuf = 0;
    bool changedFbo = false;
    bool changedBuf = false;

    explicit GLReadFboGuard(GLuint targetFbo) {
        if (g_gl.glBindFramebuffer) {
            glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &prevReadFbo);
            if (static_cast<GLuint>(prevReadFbo) != targetFbo) {
                g_gl.glBindFramebuffer(GL_READ_FRAMEBUFFER, targetFbo);
                changedFbo = true;
            }
        }
        if (targetFbo != 0) {
            glGetIntegerv(GL_READ_BUFFER, &prevReadBuf);
            if (prevReadBuf == GL_NONE) {
                glReadBuffer(GL_COLOR_ATTACHMENT0);
                changedBuf = true;
            }
        }
    }

    ~GLReadFboGuard() {
        if (changedBuf) {
            glReadBuffer(static_cast<GLenum>(prevReadBuf));
        }
        if (changedFbo && g_gl.glBindFramebuffer) {
            g_gl.glBindFramebuffer(GL_READ_FRAMEBUFFER, static_cast<GLuint>(prevReadFbo));
        }
    }
};

class DeviceStreamer {
public:
    DeviceStreamer(const char* name, XPLMDeviceID deviceId, int port, bool isPfd)
        : m_name(name), m_deviceId(deviceId), m_port(port), m_isPfd(isPfd) {}

    ~DeviceStreamer() {
        stop();
    }

    void start() {
        if (m_running.load()) return;
        m_running.store(true);
        m_workerThread = std::thread(&DeviceStreamer::workerLoop, this);

        XPLMCustomizeAvionics_t params;
        std::memset(&params, 0, sizeof(params));
        params.structSize = sizeof(XPLMCustomizeAvionics_t);
        params.deviceId = m_deviceId;
        params.drawCallbackAfter = &DeviceStreamer::drawCallback;
        params.refcon = this;

        m_avionicsId = XPLMRegisterAvionicsCallbacksEx(&params);
        if (!m_avionicsId) {
            XPLMDebugString(("G1000Streamer: ERROR - XPLMRegisterAvionicsCallbacksEx failed for " + m_name + "\n").c_str());
        } else {
            XPLMDebugString(("G1000Streamer: Hooked " + m_name + " on TCP port " + std::to_string(m_port) + "\n").c_str());
        }
    }

    void stop() {
        if (m_avionicsId) {
            XPLMUnregisterAvionicsCallbacks(m_avionicsId);
            m_avionicsId = nullptr;
        }
        m_running.store(false);
        m_cv.notify_all();

        {
            std::lock_guard<std::mutex> lk(m_sockMutex);
            shutdownSocketHandle(m_clientSock);
            shutdownSocketHandle(m_listenSock);
            // Unblock accept() on Linux/Windows if shutdown alone didn't wake listening socket
#if defined(_WIN32)
            if (m_listenSock != INVALID_SOCKET) {
                closesocket(m_listenSock);
                m_listenSock = INVALID_SOCKET;
            }
#endif
        }

        if (m_workerThread.joinable()) {
            m_workerThread.join();
        }

        {
            std::lock_guard<std::mutex> lk(m_frameMutex);
            m_staging.clear();
            m_frameReady = false;
            m_pboPrimed = false;
            m_pboIndex = 0;
        }

        if (g_gl.pboSupported && (m_pbo[0] || m_pbo[1]) && hasCurrentGLContext()) {
            g_gl.glDeleteBuffers(2, m_pbo);
            m_pbo[0] = m_pbo[1] = 0;
        } else {
            m_pbo[0] = m_pbo[1] = 0;
        }
    }

    bool isConnected() const { return m_hasClient.load(std::memory_order_relaxed); }
    uint64_t framesSent() const { return m_framesSent.load(std::memory_order_relaxed); }
    int lastWidth() const { return m_lastCapW.load(std::memory_order_relaxed); }
    int lastHeight() const { return m_lastCapH.load(std::memory_order_relaxed); }

    void resetViewportLog() {
        m_loggedViewport = false;
        m_logNextFrameStats.store(true, std::memory_order_relaxed);
        resetPboAndStaging();
    }

    // Called from xplm_Phase_Gauges (after draw) when Panel capture mode is active
    // (e.g., Aerobask Epic E1000G / Phenom 300 where SASL composites Synthetic Vision,
    // custom PT6 EIS, CAS messages, and overlays onto the 3D panel texture).
    void onPanelAfterDraw(const GLint vp[4], const CropRect& panelRect) {
        if (!panelRect.enabled()) return;
        if (vp[2] < panelRect.x + panelRect.w || vp[3] < panelRect.y + panelRect.h) {
            return;
        }
        captureViewportRect(vp, panelRect, true);
    }

private:
    static int drawCallback(XPLMDeviceID /*inDeviceID*/, int /*inIsBefore*/, void* inRefcon) {
        if (g_activePanelMode.load(std::memory_order_relaxed)) {
            // In Panel mode, let xplm_Phase_Gauges drive capture whenever it is actively firing.
            // If X-Plane pauses 3D panel rendering (e.g. external chase view), fall back gracefully
            // after 1500 ms so the Pi 4 displays never freeze.
            int64_t lastPanel = g_lastPanelFrameMs.load(std::memory_order_relaxed);
            if (lastPanel > 0 && (steadyNowMs() - lastPanel) < 1500) {
                return 1;
            }
        }
        auto* self = static_cast<DeviceStreamer*>(inRefcon);
        if (self) self->onAfterDraw();
        return 1;
    }

    void resetPboAndStaging() {
        std::lock_guard<std::mutex> lock(m_frameMutex);
        m_frameReady = false;
        m_staging.clear();
        m_pboPrimed = false;
        m_pboIndex = 0;
    }

    void onAfterDraw() {
        GLint vp[4] = {0, 0, 0, 0};
        glGetIntegerv(GL_VIEWPORT, vp);
        if (vp[2] <= 0 || vp[3] <= 0) return;
        CropRect fullVp{0, 0, vp[2], vp[3]};
        captureViewportRect(vp, fullVp, false);
    }

    void captureViewportRect(const GLint vp[4], const CropRect& baseRect, bool isPanelMode) {
        if (!m_hasClient.load(std::memory_order_relaxed)) {
            m_pboPrimed = false;
            return;
        }

        int targetFps = 25;
        CropRect crop{};
        {
            std::lock_guard<std::mutex> lk(g_configMutex);
            targetFps = g_config.targetFps;
            crop = m_isPfd ? g_config.pfdCrop : g_config.mfdCrop;
        }

        auto now = std::chrono::steady_clock::now();
        auto minInterval = std::chrono::milliseconds(1000 / targetFps);
        if (now - m_lastCapture < minInterval) {
            return;
        }
        m_lastCapture = now;

        g_gl.init();

        int capX = vp[0] + baseRect.x;
        int capY = vp[1] + baseRect.y;
        int w = baseRect.w;
        int h = baseRect.h;
        if (crop.enabled()) {
            int cx = std::min(crop.x, baseRect.w - 1);
            int cy = std::min(crop.y, baseRect.h - 1);
            w = std::min(crop.w, baseRect.w - cx);
            h = std::min(crop.h, baseRect.h - cy);
            capX = vp[0] + baseRect.x + cx;
            capY = vp[1] + baseRect.y + cy;
        }
        if (w <= 0 || h <= 0) return;

        if (!m_loggedViewport) {
            m_loggedViewport = true;
            std::ostringstream oss;
            oss << "G1000Streamer: " << m_name << " [" << (isPanelMode ? "PANEL" : "AVIONICS")
                << "] viewport=(" << vp[0] << "," << vp[1]
                << "," << vp[2] << "x" << vp[3] << "), capture=(" << capX << "," << capY
                << "," << w << "x" << h << ")\n";
            XPLMDebugString(oss.str().c_str());
        }

        m_lastCapW.store(w, std::memory_order_relaxed);
        m_lastCapH.store(h, std::memory_order_relaxed);

        size_t byteSize = static_cast<size_t>(w) * static_cast<size_t>(h) * 4;

#if defined(G1000_USE_STB)
        const GLenum readFmt = GL_RGBA;
#else
        const GLenum readFmt = GL_BGRA_EXT;
#endif

        GLPackStateGuard glGuard(g_gl.pboSupported);

        if (g_gl.pboSupported) {
            if (w != m_pboW || h != m_pboH || m_pbo[0] == 0) {
                if (m_pbo[0]) g_gl.glDeleteBuffers(2, m_pbo);
                g_gl.glGenBuffers(2, m_pbo);
                for (int i = 0; i < 2; ++i) {
                    g_gl.glBindBuffer(GL_PIXEL_PACK_BUFFER, m_pbo[i]);
                    g_gl.glBufferData(GL_PIXEL_PACK_BUFFER, static_cast<std::ptrdiff_t>(byteSize), nullptr, GL_STREAM_READ);
                }
                m_pboW = w;
                m_pboH = h;
                m_pboPrimed = false;
                m_pboIndex = 0;
            }

            int writeIdx = m_pboIndex;
            int readIdx = 1 - m_pboIndex;

            g_gl.glBindBuffer(GL_PIXEL_PACK_BUFFER, m_pbo[writeIdx]);
            glReadPixels(capX, capY, w, h, readFmt, GL_UNSIGNED_BYTE, nullptr);

            if (m_pboPrimed) {
                g_gl.glBindBuffer(GL_PIXEL_PACK_BUFFER, m_pbo[readIdx]);
                void* ptr = g_gl.glMapBuffer(GL_PIXEL_PACK_BUFFER, GL_READ_ONLY);
                if (ptr) {
                    {
                        std::lock_guard<std::mutex> lock(m_frameMutex);
                        m_staging.resize(byteSize);
                        std::memcpy(m_staging.data(), ptr, byteSize);
                        m_stagingW = w;
                        m_stagingH = h;
                        m_frameReady = true;
                    }
                    g_gl.glUnmapBuffer(GL_PIXEL_PACK_BUFFER);
                    m_cv.notify_one();
                } else {
                    GLenum err = glGetError();
                    if (!m_loggedMapWarn) {
                        m_loggedMapWarn = true;
                        XPLMDebugString(("G1000Streamer: glMapBuffer returned null for " + m_name +
                                         " (GL error " + std::to_string(err) + ")\n").c_str());
                    }
                }
            } else {
                m_pboPrimed = true;
            }

            m_pboIndex = readIdx;
        } else {
            std::vector<uint8_t> tmp(byteSize);
            glReadPixels(capX, capY, w, h, readFmt, GL_UNSIGNED_BYTE, tmp.data());
            {
                std::lock_guard<std::mutex> lock(m_frameMutex);
                m_staging.swap(tmp);
                m_stagingW = w;
                m_stagingH = h;
                m_frameReady = true;
            }
            m_cv.notify_one();
        }
    }

    bool encodeJpeg(const std::vector<uint8_t>& bottomUpPixels, int w, int h, int quality, std::vector<uint8_t>& outJpeg) {
#if defined(G1000_USE_STB)
        // Convert bottom-up RGBA -> top-down RGB (3 bytes/pixel)
        size_t srcRowBytes = static_cast<size_t>(w) * 4;
        size_t dstRowBytes = static_cast<size_t>(w) * 3;
        m_flipped.resize(dstRowBytes * static_cast<size_t>(h));

        for (int y = 0; y < h; ++y) {
            const uint8_t* src = bottomUpPixels.data() + static_cast<size_t>(h - 1 - y) * srcRowBytes;
            uint8_t* dst = m_flipped.data() + static_cast<size_t>(y) * dstRowBytes;
            for (int x = 0; x < w; ++x) {
                dst[x * 3 + 0] = src[x * 4 + 0];
                dst[x * 3 + 1] = src[x * 4 + 1];
                dst[x * 3 + 2] = src[x * 4 + 2];
            }
        }

        outJpeg.clear();
        auto writeCb = [](void* ctx, void* data, int size) {
            auto* vec = static_cast<std::vector<uint8_t>*>(ctx);
            const auto* bytes = static_cast<const uint8_t*>(data);
            vec->insert(vec->end(), bytes, bytes + size);
        };
        return stbi_write_jpg_to_func(writeCb, &outJpeg, w, h, 3, m_flipped.data(), quality) != 0 && !outJpeg.empty();
#else
        if (!g_gdiplusReady) return false;

        size_t rowBytes = static_cast<size_t>(w) * 4;
        m_flipped.resize(rowBytes * static_cast<size_t>(h));

        for (int y = 0; y < h; ++y) {
            const uint8_t* srcRow = bottomUpPixels.data() + static_cast<size_t>(h - 1 - y) * rowBytes;
            uint8_t* dstRow = m_flipped.data() + static_cast<size_t>(y) * rowBytes;
            std::memcpy(dstRow, srcRow, rowBytes);
        }

        Gdiplus::Bitmap bmp(w, h, static_cast<INT>(rowBytes), PixelFormat32bppRGB, m_flipped.data());

        IStream* pStream = nullptr;
        if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &pStream))) {
            return false;
        }

        ULONG q = static_cast<ULONG>(quality);
        Gdiplus::EncoderParameters encParams;
        encParams.Count = 1;
        encParams.Parameter[0].Guid = Gdiplus::EncoderQuality;
        encParams.Parameter[0].Type = Gdiplus::EncoderParameterValueTypeLong;
        encParams.Parameter[0].NumberOfValues = 1;
        encParams.Parameter[0].Value = &q;

        Gdiplus::Status st = bmp.Save(pStream, &g_jpegClsid, &encParams);
        bool ok = false;
        if (st == Gdiplus::Ok) {
            HGLOBAL hMem = nullptr;
            if (SUCCEEDED(GetHGlobalFromStream(pStream, &hMem))) {
                STATSTG stat = {};
                if (SUCCEEDED(pStream->Stat(&stat, STATFLAG_NONAME))) {
                    size_t jpegSize = static_cast<size_t>(stat.cbSize.QuadPart);
                    SIZE_T maxAlloc = GlobalSize(hMem);
                    if (jpegSize > 0 && jpegSize <= static_cast<size_t>(maxAlloc)) {
                        void* pData = GlobalLock(hMem);
                        if (pData) {
                            outJpeg.resize(jpegSize);
                            std::memcpy(outJpeg.data(), pData, jpegSize);
                            ok = true;
                            GlobalUnlock(hMem);
                        }
                    }
                }
            }
        }
        pStream->Release();
        return ok;
#endif
    }

    static bool sendFramePacket(SocketHandle client, const uint8_t* data, size_t len) {
        uint8_t header[8];
        header[0] = 'G'; header[1] = '1'; header[2] = '0'; header[3] = '0';
        uint32_t netLen = htonl(static_cast<uint32_t>(len));
        std::memcpy(header + 4, &netLen, 4);
        if (!sendAll(client, reinterpret_cast<const char*>(header), 8)) return false;
        if (len > 0 && !sendAll(client, reinterpret_cast<const char*>(data), len)) return false;
        return true;
    }

    void workerLoop() {
#if defined(_WIN32) && !defined(G1000_USE_STB)
        HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        bool comInitialized = SUCCEEDED(comHr);
#endif
        SocketHandle listenSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (listenSock == kInvalidSocket) {
            XPLMDebugString(("G1000Streamer: ERROR - socket() failed for " + m_name + "\n").c_str());
#if defined(_WIN32) && !defined(G1000_USE_STB)
            if (comInitialized) CoUninitialize();
#endif
            return;
        }

        int opt = 1;
        setsockopt(listenSock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&opt), sizeof(opt));

        std::string bindIp;
        {
            std::lock_guard<std::mutex> lk(g_configMutex);
            bindIp = g_config.bindIp;
        }

        sockaddr_in addr = {};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(static_cast<uint16_t>(m_port));
        if (inet_pton(AF_INET, bindIp.c_str(), &addr.sin_addr) != 1) {
            addr.sin_addr.s_addr = htonl(INADDR_ANY);
        }

        if (bind(listenSock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0 ||
            listen(listenSock, 1) != 0) {
            XPLMDebugString(("G1000Streamer: ERROR - bind/listen failed on " + bindIp + ":" +
                             std::to_string(m_port) + " for " + m_name + "\n").c_str());
            closeSocketHandle(listenSock);
#if defined(_WIN32) && !defined(G1000_USE_STB)
            if (comInitialized) CoUninitialize();
#endif
            return;
        }

        {
            std::lock_guard<std::mutex> lk(m_sockMutex);
            m_listenSock = listenSock;
        }

        std::vector<uint8_t> localPixels;
        std::vector<uint8_t> jpegBuf;

        while (m_running.load()) {
            SocketHandle client = accept(listenSock, nullptr, nullptr);
            if (client == kInvalidSocket) {
                if (!m_running.load()) break;
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                continue;
            }

            configureClientSocket(client);
            resetPboAndStaging();

            {
                std::lock_guard<std::mutex> lk(m_sockMutex);
                m_clientSock = client;
            }
            m_hasClient.store(true, std::memory_order_relaxed);
            XPLMDebugString(("G1000Streamer: Client connected to " + m_name + " (port " + std::to_string(m_port) + ")\n").c_str());

            auto lastPacketSent = std::chrono::steady_clock::now();

            while (m_running.load()) {
                int w = 0, h = 0;
                bool gotFrame = false;
                {
                    std::unique_lock<std::mutex> lock(m_frameMutex);
                    m_cv.wait_for(lock, std::chrono::milliseconds(250), [this]() {
                        return m_frameReady || !m_running.load();
                    });
                    if (!m_running.load()) break;
                    if (m_frameReady) {
                        localPixels.swap(m_staging);
                        w = m_stagingW;
                        h = m_stagingH;
                        m_frameReady = false;
                        gotFrame = true;
                    }
                }

                if (gotFrame) {
                    if (m_logNextFrameStats.exchange(false, std::memory_order_relaxed)) {
                        size_t totalPx = static_cast<size_t>(w) * static_cast<size_t>(h);
                        size_t sampled = 0;
                        size_t nonBlack = 0;
                        uint8_t maxRgb = 0;
                        for (size_t i = 0; i < totalPx; i += 16) {
                            const uint8_t* px = localPixels.data() + i * 4;
                            uint8_t mx = std::max(px[0], std::max(px[1], px[2]));
                            if (mx > maxRgb) maxRgb = mx;
                            if (mx > 8) ++nonBlack;
                            ++sampled;
                        }
                        int pct = sampled ? static_cast<int>((nonBlack * 100) / sampled) : 0;
                        std::ostringstream oss;
                        oss << "G1000Streamer: " << m_name << " first frame stats (" << w << "x" << h
                            << ") maxRGB=" << static_cast<int>(maxRgb) << " nonBlack=" << pct << "%\n";
                        XPLMDebugString(oss.str().c_str());
                    }

                    int quality = 80;
                    {
                        std::lock_guard<std::mutex> lk(g_configMutex);
                        quality = g_config.jpegQuality;
                    }
                    if (encodeJpeg(localPixels, w, h, quality, jpegBuf)) {
                        if (!sendFramePacket(client, jpegBuf.data(), jpegBuf.size())) {
                            break;
                        }
                        lastPacketSent = std::chrono::steady_clock::now();
                        m_framesSent.fetch_add(1, std::memory_order_relaxed);
                    }
                } else {
                    // Send 0-length heartbeat every 1000 ms while paused / menu / non-G1000 aircraft
                    auto now = std::chrono::steady_clock::now();
                    if (now - lastPacketSent >= std::chrono::milliseconds(1000)) {
                        if (!sendFramePacket(client, nullptr, 0)) {
                            break;
                        }
                        lastPacketSent = now;
                    }
                }
            }

            m_hasClient.store(false, std::memory_order_relaxed);
            {
                std::lock_guard<std::mutex> lk(m_sockMutex);
                closeSocketHandle(m_clientSock);
                m_clientSock = kInvalidSocket;
            }
            resetPboAndStaging();
            XPLMDebugString(("G1000Streamer: Client disconnected from " + m_name + "\n").c_str());
        }

        {
            std::lock_guard<std::mutex> lk(m_sockMutex);
            closeSocketHandle(m_listenSock);
            m_listenSock = kInvalidSocket;
        }

#if defined(_WIN32) && !defined(G1000_USE_STB)
        if (comInitialized) CoUninitialize();
#endif
    }

    std::string m_name;
    XPLMDeviceID m_deviceId;
    int m_port;
    bool m_isPfd;
    XPLMAvionicsID m_avionicsId = nullptr;

    GLuint m_pbo[2] = {0, 0};
    int m_pboW = 0;
    int m_pboH = 0;
    int m_pboIndex = 0;
    bool m_pboPrimed = false;
    bool m_loggedViewport = false;
    bool m_loggedMapWarn = false;
    std::atomic<bool> m_logNextFrameStats{true};
    std::chrono::steady_clock::time_point m_lastCapture{};

    std::mutex m_frameMutex;
    std::condition_variable m_cv;
    std::vector<uint8_t> m_staging;
    std::vector<uint8_t> m_flipped;
    int m_stagingW = 0;
    int m_stagingH = 0;
    bool m_frameReady = false;

    std::mutex m_sockMutex;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_hasClient{false};
    std::atomic<uint64_t> m_framesSent{0};
    std::atomic<int> m_lastCapW{0};
    std::atomic<int> m_lastCapH{0};
    SocketHandle m_listenSock = kInvalidSocket;
    SocketHandle m_clientSock = kInvalidSocket;
    std::thread m_workerThread;
};

static std::unique_ptr<DeviceStreamer> g_pfdStreamer;
static std::unique_ptr<DeviceStreamer> g_mfdStreamer;
static XPLMMenuID g_menuId = nullptr;
static int g_parentMenuItem = -1;

static const char* panelSlotName(PanelSlot slot) {
    switch (slot) {
        case PanelSlot::EarlyRt1: return "EarlyRt1";
        case PanelSlot::EarlyRt2: return "EarlyRt2";
        case PanelSlot::LateRt1: return "LateRt1";
        case PanelSlot::LateRt2: return "LateRt2";
        case PanelSlot::WindowRt1: return "WinRt1";
        case PanelSlot::WindowRt2: return "WinRt2";
        default: return "None";
    }
}

static void resetPanelProbeState() {
    g_lockedPanelSlot.store(static_cast<int>(PanelSlot::None), std::memory_order_relaxed);
    g_lastProbeMs = 0;
    g_probeAttemptCount = 0;
    g_probeActiveThisFrame = false;
    for (auto& s : g_probeSamples) s = PanelProbeSample{};
    std::memset(g_recordedPanelFbo, 0, sizeof(g_recordedPanelFbo));
    std::memset(g_recordedPanelVp, 0, sizeof(g_recordedPanelVp));
}

// Reads two small 32x32 patches inside a rect (center & top status bar) synchronously
// and returns the maximum RGB channel value (0..255).
static int sampleRectMaxRgb(const GLint vp[4], int rx, int ry, int rw, int rh) {
    if (rw <= 0 || rh <= 0) return -1;
    if (rx < 0 || ry < 0 || rx + rw > vp[2] || ry + rh > vp[3]) return -1;

    static constexpr int kPatch = 32;
    uint8_t buf[kPatch * kPatch * 4];
    int pts[2][2] = {
        { vp[0] + rx + std::max(0, rw / 2 - kPatch / 2),       vp[1] + ry + std::max(0, rh / 2 - kPatch / 2) },
        { vp[0] + rx + std::max(0, rw / 2 - kPatch / 2),       vp[1] + ry + std::max(0, rh - 64 - kPatch / 2) }
    };
    int maxVal = 0;
    for (int p = 0; p < 2; ++p) {
        int px = std::min(pts[p][0], vp[0] + vp[2] - kPatch);
        int py = std::min(pts[p][1], vp[1] + vp[3] - kPatch);
        if (px < vp[0] || py < vp[1]) continue;
        std::memset(buf, 0, sizeof(buf));
        glReadPixels(px, py, kPatch, kPatch, GL_RGBA, GL_UNSIGNED_BYTE, buf);
        for (size_t i = 0; i < sizeof(buf); i += 4) {
            int m = std::max(static_cast<int>(buf[i]),
                             std::max(static_cast<int>(buf[i + 1]), static_cast<int>(buf[i + 2])));
            if (m > maxVal) maxVal = m;
        }
    }
    return maxVal;
}

static PanelProbeSample runProbeOnFbo(GLuint targetFbo, GLint origDrawFbo, GLint origReadFbo,
                                      const GLint vp[4], const CropRect& pfdRect, const CropRect& mfdRect) {
    PanelProbeSample s{};
    s.drawFbo = origDrawFbo;
    s.readFbo = origReadFbo;

    if (targetFbo != 0 && g_gl.glIsFramebuffer && !g_gl.glIsFramebuffer(targetFbo)) {
        return s;
    }

    GLReadFboGuard fboGuard(targetFbo);
    if (targetFbo != 0 && g_gl.glCheckFramebufferStatus &&
        g_gl.glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        return s;
    }

    glGetIntegerv(GL_READ_BUFFER, &s.readBuf);
    if (targetFbo != 0 && g_gl.glGetFramebufferAttachmentParameteriv) {
        g_gl.glGetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                                   GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME, &s.texId);
    }

    GLPackStateGuard packGuard(g_gl.pboSupported);
    s.r0 = sampleRectMaxRgb(vp, 0, 0, 1024, 768);
    s.r1 = sampleRectMaxRgb(vp, pfdRect.x, pfdRect.y, pfdRect.w, pfdRect.h);
    s.r2 = sampleRectMaxRgb(vp, mfdRect.x, mfdRect.y, mfdRect.w, mfdRect.h);
    int flippedPfdY = std::max(0, vp[3] - pfdRect.y - pfdRect.h);
    s.r3 = sampleRectMaxRgb(vp, pfdRect.x, flippedPfdY, pfdRect.w, pfdRect.h);
    s.valid = true;
    return s;
}

static void captureFromPanelFbo(GLuint targetFbo, const GLint vp[4],
                                const CropRect& pfdRect, const CropRect& mfdRect) {
    if (targetFbo != 0 && g_gl.glIsFramebuffer && !g_gl.glIsFramebuffer(targetFbo)) {
        return;
    }
    GLReadFboGuard fboGuard(targetFbo);
    if (targetFbo != 0 && g_gl.glCheckFramebufferStatus &&
        g_gl.glCheckFramebufferStatus(GL_READ_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        return;
    }
    if (vp[2] >= pfdRect.x + pfdRect.w && vp[3] >= pfdRect.y + pfdRect.h) {
        g_lastPanelFrameMs.store(steadyNowMs(), std::memory_order_relaxed);
    }
    if (g_pfdStreamer) g_pfdStreamer->onPanelAfterDraw(vp, pfdRect);
    if (g_mfdStreamer) g_mfdStreamer->onPanelAfterDraw(vp, mfdRect);
}

static int panelGaugesDrawCallback(XPLMDrawingPhase /*inPhase*/, int /*inIsBefore*/, void* inRefcon) {
    if (!g_activePanelMode.load(std::memory_order_relaxed)) {
        return 1;
    }

    g_gl.init();

    if (!g_drPanelRenderType) {
        g_drPanelRenderType = XPLMFindDataRef("sim/graphics/view/panel_render_type");
    }
    int renderType = g_drPanelRenderType ? XPLMGetDatai(g_drPanelRenderType) : 2;
    if (renderType != 1 && renderType != 2) {
        return 1;
    }

    GLint vp[4] = {0, 0, 0, 0};
    glGetIntegerv(GL_VIEWPORT, vp);
    if (vp[2] <= 0 || vp[3] <= 0) return 1;

    GLint drawFbo = 0;
    GLint readFbo = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &drawFbo);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &readFbo);

    CropRect pfdRect{}, mfdRect{};
    {
        std::lock_guard<std::mutex> lk(g_panelStateMutex);
        pfdRect = g_activePfdPanelRect;
        mfdRect = g_activeMfdPanelRect;
    }

    if (vp[2] >= pfdRect.x + pfdRect.w && vp[3] >= pfdRect.y + pfdRect.h) {
        g_recordedPanelFbo[renderType] = static_cast<GLuint>(drawFbo);
        for (int i = 0; i < 4; ++i) g_recordedPanelVp[renderType][i] = vp[i];
    }

    bool isLate = (reinterpret_cast<intptr_t>(inRefcon) == 2);
    PanelSlot mySlot = isLate
        ? ((renderType == 2) ? PanelSlot::LateRt2 : PanelSlot::LateRt1)
        : ((renderType == 2) ? PanelSlot::EarlyRt2 : PanelSlot::EarlyRt1);

    PanelSlot locked = static_cast<PanelSlot>(g_lockedPanelSlot.load(std::memory_order_relaxed));
    if (locked != PanelSlot::None) {
        if (locked == mySlot) {
            captureFromPanelFbo(static_cast<GLuint>(drawFbo), vp, pfdRect, mfdRect);
        }
        return 1;
    }

    // Not locked yet: trigger one probe sweep per second across Early, Late, and Window slots
    int64_t nowMs = steadyNowMs();
    if (!g_probeActiveThisFrame && (nowMs - g_lastProbeMs >= 1000)) {
        g_probeActiveThisFrame = true;
        g_lastProbeMs = nowMs;
        ++g_probeAttemptCount;
        for (auto& s : g_probeSamples) s = PanelProbeSample{};
    }

    if (g_probeActiveThisFrame && vp[2] >= pfdRect.x + pfdRect.w && vp[3] >= pfdRect.y + pfdRect.h) {
        g_probeSamples[static_cast<int>(mySlot)] =
            runProbeOnFbo(static_cast<GLuint>(drawFbo), drawFbo, readFbo, vp, pfdRect, mfdRect);
    }

    return 1;
}

static int panelWindowDrawCallback(XPLMDrawingPhase /*inPhase*/, int /*inIsBefore*/, void* /*inRefcon*/) {
    if (!g_activePanelMode.load(std::memory_order_relaxed)) {
        return 1;
    }

    g_gl.init();

    CropRect pfdRect{}, mfdRect{};
    {
        std::lock_guard<std::mutex> lk(g_panelStateMutex);
        pfdRect = g_activePfdPanelRect;
        mfdRect = g_activeMfdPanelRect;
    }

    PanelSlot locked = static_cast<PanelSlot>(g_lockedPanelSlot.load(std::memory_order_relaxed));
    if (locked == PanelSlot::WindowRt1 || locked == PanelSlot::WindowRt2) {
        int rt = (locked == PanelSlot::WindowRt2) ? 2 : 1;
        if (g_recordedPanelFbo[rt] != 0 && g_recordedPanelVp[rt][2] > 0) {
            captureFromPanelFbo(g_recordedPanelFbo[rt], g_recordedPanelVp[rt], pfdRect, mfdRect);
        }
        return 1;
    }

    if (locked != PanelSlot::None || !g_probeActiveThisFrame) {
        return 1;
    }

    g_probeActiveThisFrame = false;

    GLint origDrawFbo = 0, origReadFbo = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &origDrawFbo);
    glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &origReadFbo);

    for (int rt = 1; rt <= 2; ++rt) {
        if (g_recordedPanelFbo[rt] != 0 && g_recordedPanelVp[rt][2] > 0) {
            PanelSlot slot = (rt == 2) ? PanelSlot::WindowRt2 : PanelSlot::WindowRt1;
            g_probeSamples[static_cast<int>(slot)] = runProbeOnFbo(
                g_recordedPanelFbo[rt], static_cast<GLint>(g_recordedPanelFbo[rt]), origReadFbo,
                g_recordedPanelVp[rt], pfdRect, mfdRect);
        }
    }

    int targetRt = g_activePanelRenderType.load(std::memory_order_relaxed);
    auto slotAllowed = [targetRt](PanelSlot s) {
        if (targetRt < 0) return true;
        int rt = (s == PanelSlot::EarlyRt2 || s == PanelSlot::LateRt2 || s == PanelSlot::WindowRt2) ? 2 : 1;
        return rt == targetRt;
    };
    // Choose the best post-SASL slot:
    // If Late sees bright Aerobask rect and Early does NOT -> Late runs after SASL (FIFO).
    // If Early sees bright Aerobask rect and Late does NOT -> Early runs after SASL (LIFO).
    // Otherwise prefer Window (guaranteed after all Gauges callbacks), then Late, then Early.
    // Prefer rt=2 (3D lit) over rt=1 (3D non-lit), and both-screens-bright over one-screen-bright.
    PanelSlot winner = PanelSlot::None;
    for (int pass = 0; pass < 2 && winner == PanelSlot::None; ++pass) {
        auto check = (pass == 0) ? +[](const PanelProbeSample& s) { return s.valid && s.r1 > 16 && s.r2 > 16; }
                                 : +[](const PanelProbeSample& s) { return s.valid && (s.r1 > 16 || s.r2 > 16); };
        const int rts[2] = {2, 1};
        for (int rt : rts) {
            PanelSlot sEarly = (rt == 2) ? PanelSlot::EarlyRt2 : PanelSlot::EarlyRt1;
            PanelSlot sLate  = (rt == 2) ? PanelSlot::LateRt2  : PanelSlot::LateRt1;
            PanelSlot sWin   = (rt == 2) ? PanelSlot::WindowRt2 : PanelSlot::WindowRt1;
            if (!slotAllowed(sLate)) continue;

            bool eOk = check(g_probeSamples[static_cast<int>(sEarly)]);
            bool lOk = check(g_probeSamples[static_cast<int>(sLate)]);
            bool wOk = check(g_probeSamples[static_cast<int>(sWin)]);

            if (lOk && !eOk) { winner = sLate; break; }
            if (eOk && !lOk) { winner = sEarly; break; }
            if (wOk)         { winner = sWin; break; }
            if (lOk)         { winner = sLate; break; }
            if (eOk)         { winner = sEarly; break; }
        }
    }

    if (g_probeAttemptCount <= 2 || g_probeAttemptCount == 5 || winner != PanelSlot::None) {
        std::ostringstream oss;
        oss << "G1000Streamer: Panel probe #" << g_probeAttemptCount << " (targetRt=" << targetRt << "):";
        for (int i = 1; i <= 6; ++i) {
            const auto& s = g_probeSamples[i];
            if (!s.valid) continue;
            oss << " " << panelSlotName(static_cast<PanelSlot>(i))
                << "(dfbo=" << s.drawFbo << ",rfbo=" << s.readFbo << ",tex=" << s.texId
                << ",rb=0x" << std::hex << s.readBuf << std::dec
                << ",r0=" << s.r0 << ",r1=" << s.r1 << ",r2=" << s.r2 << ",r3=" << s.r3 << ")";
        }
        oss << "\n";
        XPLMDebugString(oss.str().c_str());
    }

    if (winner != PanelSlot::None) {
        const auto& ws = g_probeSamples[static_cast<int>(winner)];
        g_lockedPanelSlot.store(static_cast<int>(winner), std::memory_order_relaxed);
        if (g_pfdStreamer) g_pfdStreamer->resetViewportLog();
        if (g_mfdStreamer) g_mfdStreamer->resetViewportLog();
        std::ostringstream oss;
        oss << "G1000Streamer: Locked PANEL capture to " << panelSlotName(winner)
            << " (fbo=" << ws.drawFbo << ", tex=" << ws.texId
            << ", pfdMax=" << ws.r1 << ", mfdMax=" << ws.r2 << ")\n";
        XPLMDebugString(oss.str().c_str());
    }

    return 1;
}

static void unhookPanelLateDraw() {
    if (g_panelLateHooked) {
        XPLMUnregisterDrawCallback(&panelGaugesDrawCallback, xplm_Phase_Gauges, 0, reinterpret_cast<void*>(static_cast<intptr_t>(2)));
        g_panelLateHooked = false;
    }
}

static void rehookPanelDrawTail() {
    unhookPanelLateDraw();
    XPLMRegisterDrawCallback(&panelGaugesDrawCallback, xplm_Phase_Gauges, 0, reinterpret_cast<void*>(static_cast<intptr_t>(2)));
    g_panelLateHooked = true;
}

static void ensureBasePanelHooks() {
    if (!g_panelEarlyHooked) {
        XPLMRegisterDrawCallback(&panelGaugesDrawCallback, xplm_Phase_Gauges, 0, reinterpret_cast<void*>(static_cast<intptr_t>(1)));
        g_panelEarlyHooked = true;
    }
    if (!g_panelWindowHooked) {
        XPLMRegisterDrawCallback(&panelWindowDrawCallback, xplm_Phase_Window, 1, nullptr);
        g_panelWindowHooked = true;
    }
}

static void unhookAllPanelDraws() {
    unhookPanelLateDraw();
    if (g_panelEarlyHooked) {
        XPLMUnregisterDrawCallback(&panelGaugesDrawCallback, xplm_Phase_Gauges, 0, reinterpret_cast<void*>(static_cast<intptr_t>(1)));
        g_panelEarlyHooked = false;
    }
    if (g_panelWindowHooked) {
        XPLMUnregisterDrawCallback(&panelWindowDrawCallback, xplm_Phase_Window, 1, nullptr);
        g_panelWindowHooked = false;
    }
}

static float rehookFlightLoopCallback(float /*inElapsedSinceLastCall*/, float /*inElapsedTimeSinceLastFlightLoop*/, int /*inCounter*/, void* /*inRefcon*/) {
    if (!g_activePanelMode.load(std::memory_order_relaxed)) {
        g_rehookPassRemaining = 0;
        return 0.0f;
    }
    rehookPanelDrawTail();
    resetPanelProbeState();
    if (g_pfdStreamer) g_pfdStreamer->resetViewportLog();
    if (g_mfdStreamer) g_mfdStreamer->resetViewportLog();
    XPLMDebugString("G1000Streamer: Re-hooked xplm_Phase_Gauges (after-draw) at tail and reset panel auto-probe.\n");
    --g_rehookPassRemaining;
    return (g_rehookPassRemaining > 0) ? 4.0f : 0.0f;
}

static void updateCaptureModeForCurrentAircraft() {
    Config cfg;
    {
        std::lock_guard<std::mutex> lk(g_configMutex);
        cfg = g_config;
    }

    std::string acfName;
    CropRect autoPfd{};
    CropRect autoMfd{};
    bool foundAerobask = detectAerobaskG1000Json(acfName, autoPfd, autoMfd);

    bool usePanel = false;
    std::string reason = "avionics";
    CropRect pfdRect{1536, 0, 1024, 768};
    CropRect mfdRect{1536, 768, 1024, 768};

    if (cfg.captureMode == CaptureMode::Panel) {
        usePanel = true;
        reason = "config.ini capture_mode=panel";
        if (foundAerobask) { pfdRect = autoPfd; mfdRect = autoMfd; }
    } else if (cfg.captureMode == CaptureMode::Auto && foundAerobask) {
        usePanel = true;
        reason = "auto-detected Aerobask config/g1000.json";
        pfdRect = autoPfd;
        mfdRect = autoMfd;
    } else {
        usePanel = false;
        reason = (cfg.captureMode == CaptureMode::Avionics)
                 ? "config.ini capture_mode=avionics"
                 : "standard X-Plane avionics";
    }

    if (cfg.pfdPanelRect.enabled()) pfdRect = cfg.pfdPanelRect;
    if (cfg.mfdPanelRect.enabled()) mfdRect = cfg.mfdPanelRect;

    {
        std::lock_guard<std::mutex> lk(g_panelStateMutex);
        g_activePfdPanelRect = pfdRect;
        g_activeMfdPanelRect = mfdRect;
        g_activeAircraftDesc = acfName.empty() ? "(none)" : acfName;
        g_activeModeReason = reason;
    }
    g_activePanelMode.store(usePanel, std::memory_order_relaxed);
    g_activePanelRenderType.store(cfg.panelRenderType, std::memory_order_relaxed);
    g_lastPanelFrameMs.store(0, std::memory_order_relaxed);
    resetPanelProbeState();

    if (g_pfdStreamer) g_pfdStreamer->resetViewportLog();
    if (g_mfdStreamer) g_mfdStreamer->resetViewportLog();

    if (usePanel) {
        ensureBasePanelHooks();
        rehookPanelDrawTail();
        if (g_rehookFlightLoop) {
            g_rehookPassRemaining = 2; // Re-hook at +2s and +6s so we always run AFTER SASL registers its draw callback
            XPLMScheduleFlightLoop(g_rehookFlightLoop, 2.0f, 1);
        }
        std::ostringstream oss;
        oss << "G1000Streamer: Switched to PANEL capture mode for '" << acfName
            << "' (" << reason << ") - PFD=(" << pfdRect.x << "," << pfdRect.y << "," << pfdRect.w << "x" << pfdRect.h
            << ") MFD=(" << mfdRect.x << "," << mfdRect.y << "," << mfdRect.w << "x" << mfdRect.h << ")\n";
        XPLMDebugString(oss.str().c_str());
    } else {
        unhookPanelLateDraw();
        if (g_rehookFlightLoop) {
            g_rehookPassRemaining = 0;
            XPLMScheduleFlightLoop(g_rehookFlightLoop, 0.0f, 1);
        }
        std::ostringstream oss;
        oss << "G1000Streamer: Using AVIONICS capture mode for '" << (acfName.empty() ? "(none)" : acfName)
            << "' (" << reason << ")\n";
        XPLMDebugString(oss.str().c_str());
    }
}

static void menuHandler(void* /*inMenuRef*/, void* inItemRef) {
    intptr_t cmd = reinterpret_cast<intptr_t>(inItemRef);
    if (cmd == 1) {
        loadConfig();
        updateCaptureModeForCurrentAircraft();
    } else if (cmd == 2) {
        std::string acf, reason;
        CropRect pr{}, mr{};
        {
            std::lock_guard<std::mutex> lk(g_panelStateMutex);
            acf = g_activeAircraftDesc;
            reason = g_activeModeReason;
            pr = g_activePfdPanelRect;
            mr = g_activeMfdPanelRect;
        }
        bool panelMode = g_activePanelMode.load(std::memory_order_relaxed);
        std::ostringstream oss;
        oss << "G1000Streamer Status: Aircraft='" << acf << "', Mode="
            << (panelMode ? "PANEL" : "AVIONICS") << " (" << reason << ")";
        if (panelMode) {
            PanelSlot slot = static_cast<PanelSlot>(g_lockedPanelSlot.load(std::memory_order_relaxed));
            oss << " [Slot=" << panelSlotName(slot)
                << " PFD=" << pr.x << "," << pr.y << "," << pr.w << "x" << pr.h
                << " MFD=" << mr.x << "," << mr.y << "," << mr.w << "x" << mr.h << "]";
        }
        oss << " | PFD="
            << (g_pfdStreamer && g_pfdStreamer->isConnected() ? "CONNECTED" : "WAITING")
            << " (" << (g_pfdStreamer ? g_pfdStreamer->framesSent() : 0) << " frames, "
            << (g_pfdStreamer ? g_pfdStreamer->lastWidth() : 0) << "x"
            << (g_pfdStreamer ? g_pfdStreamer->lastHeight() : 0) << "), MFD="
            << (g_mfdStreamer && g_mfdStreamer->isConnected() ? "CONNECTED" : "WAITING")
            << " (" << (g_mfdStreamer ? g_mfdStreamer->framesSent() : 0) << " frames, "
            << (g_mfdStreamer ? g_mfdStreamer->lastWidth() : 0) << "x"
            << (g_mfdStreamer ? g_mfdStreamer->lastHeight() : 0) << ")\n";
        XPLMDebugString(oss.str().c_str());
    } else if (cmd == 3) {
        updateCaptureModeForCurrentAircraft();
    }
}

PLUGIN_API int XPluginStart(char* outName, char* outSig, char* outDesc) {
    std::strcpy(outName, "G1000Streamer");
    std::strcpy(outSig, "rpc.cyberflight.g1000streamer");
    std::strcpy(outDesc, "Streams X-Plane 12 G1000 PFD & MFD textures over TCP to Raspberry Pi 4");

#if defined(_WIN32)
    WSADATA wsaData;
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) {
        XPLMDebugString("G1000Streamer: ERROR - WSAStartup failed.\n");
        return 0;
    }
  #ifndef G1000_USE_STB
    Gdiplus::GdiplusStartupInput gdipInput;
    if (Gdiplus::GdiplusStartup(&g_gdiplusToken, &gdipInput, nullptr) != Gdiplus::Ok ||
        !getEncoderClsid(L"image/jpeg", &g_jpegClsid)) {
        XPLMDebugString("G1000Streamer: ERROR - GDI+ JPEG encoder initialization failed.\n");
        if (g_gdiplusToken) {
            Gdiplus::GdiplusShutdown(g_gdiplusToken);
            g_gdiplusToken = 0;
        }
        WSACleanup();
        return 0;
    }
    g_gdiplusReady = true;
  #endif
#endif

    loadConfig();

    int pfdPort, mfdPort;
    {
        std::lock_guard<std::mutex> lk(g_configMutex);
        pfdPort = g_config.pfdPort;
        mfdPort = g_config.mfdPort;
    }

    g_pfdStreamer = std::make_unique<DeviceStreamer>("G1000_PFD_1", xplm_device_G1000_PFD_1, pfdPort, true);
    g_mfdStreamer = std::make_unique<DeviceStreamer>("G1000_MFD", xplm_device_G1000_MFD, mfdPort, false);

    XPLMMenuID pluginsMenu = XPLMFindPluginsMenu();
    if (pluginsMenu) {
        g_parentMenuItem = XPLMAppendMenuItem(pluginsMenu, "G1000Streamer", nullptr, 0);
        if (g_parentMenuItem >= 0) {
            g_menuId = XPLMCreateMenu("G1000Streamer", pluginsMenu, g_parentMenuItem, menuHandler, nullptr);
            if (g_menuId) {
                XPLMAppendMenuItem(g_menuId, "Reload config.ini", reinterpret_cast<void*>(static_cast<intptr_t>(1)), 0);
                XPLMAppendMenuItem(g_menuId, "Log Status to Log.txt", reinterpret_cast<void*>(static_cast<intptr_t>(2)), 0);
                XPLMAppendMenuItem(g_menuId, "Re-hook After SASL (Panel Mode)", reinterpret_cast<void*>(static_cast<intptr_t>(3)), 0);
            }
        }
    }

    XPLMCreateFlightLoop_t flParams;
    std::memset(&flParams, 0, sizeof(flParams));
    flParams.structSize = sizeof(XPLMCreateFlightLoop_t);
    flParams.phase = xplm_FlightLoop_Phase_AfterFlightModel;
    flParams.callbackFunc = &rehookFlightLoopCallback;
    flParams.refcon = nullptr;
    g_rehookFlightLoop = XPLMCreateFlightLoop(&flParams);

    return 1;
}

PLUGIN_API void XPluginStop(void) {
    unhookAllPanelDraws();
    if (g_rehookFlightLoop) {
        XPLMDestroyFlightLoop(g_rehookFlightLoop);
        g_rehookFlightLoop = nullptr;
    }
    if (g_menuId) {
        XPLMDestroyMenu(g_menuId);
        g_menuId = nullptr;
    }
    g_pfdStreamer.reset();
    g_mfdStreamer.reset();

#if defined(_WIN32)
  #ifndef G1000_USE_STB
    g_gdiplusReady = false;
    if (g_gdiplusToken) {
        Gdiplus::GdiplusShutdown(g_gdiplusToken);
        g_gdiplusToken = 0;
    }
  #endif
    WSACleanup();
#endif
}

PLUGIN_API int XPluginEnable(void) {
    ensureBasePanelHooks();
    if (g_pfdStreamer) g_pfdStreamer->start();
    if (g_mfdStreamer) g_mfdStreamer->start();
    updateCaptureModeForCurrentAircraft();
    return 1;
}

PLUGIN_API void XPluginDisable(void) {
    unhookAllPanelDraws();
    if (g_pfdStreamer) g_pfdStreamer->stop();
    if (g_mfdStreamer) g_mfdStreamer->stop();
}

PLUGIN_API void XPluginReceiveMessage(XPLMPluginID /*inFrom*/, int inMsg, void* inParam) {
    if (inMsg == XPLM_MSG_PLANE_LOADED && reinterpret_cast<intptr_t>(inParam) == 0) {
        updateCaptureModeForCurrentAircraft();
    }
}
