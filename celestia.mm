// Celestia — dylib-модуль для MLBB (iOS). ImGui + Metal, in-game меню, v0.4.
// Загружается через LC_LOAD_DYLIB в UnityFramework (install_name @executable_path/Frameworks/libswift_StringProcessing.dylib).
// Жест: свайп тремя пальцами вверх/вниз — открыть/закрыть меню.
// Встроенный HTTP debug-сервер на порту SB_SRV_PORT (auth sb:celestia): log/ls/get/put/del/info.

#import <Foundation/Foundation.h>
#import <UIKit/UIKit.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>
#import <QuartzCore/CAMetalLayer.h>
#import <objc/runtime.h>
#import <mach-o/dyld.h>
#include <unistd.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <cfloat>
#include <vector>
#include <string>
#include <algorithm>
#include <cstdlib>
#include <cstdint>
#include <map>
#include <sstream>
#include <mutex>
#include <atomic>
#include <thread>

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <dirent.h>
#include <fcntl.h>
#include <errno.h>
#include <signal.h>
#include <execinfo.h>

#include "imgui.h"
#include "imgui_impl_metal.h"
#include "sb_font.h"
#include "sb_avatar.h"

// ---------------------------------------------------------------------------
// Лог (Library/Caches/.cache_state — без Documents, вне манифеста игры)
// ---------------------------------------------------------------------------

static std::mutex g_log_mu;
static std::string g_home;
static char g_ip[64] = "0.0.0.0";
static const int SB_SRV_PORT = 8088;

static NSString *sb_log_path(void) {
    static NSString *path = nil;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        NSString *cache = [NSSearchPathForDirectoriesInDomains(NSCachesDirectory, NSUserDomainMask, YES) firstObject];
        path = [cache stringByAppendingPathComponent:@".cache_state"];
    });
    return path;
}

static void sb_logf(const char *fmt, ...) {
    std::lock_guard<std::mutex> lk(g_log_mu);
    FILE *f = fopen([sb_log_path() UTF8String], "a");
    if (!f) return;
    time_t t = time(NULL);
    struct tm tmv; localtime_r(&t, &tmv);
    char ts[32]; strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tmv);
    fprintf(f, "[%s] ", ts);
    va_list ap; va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fprintf(f, "\n");
    fclose(f);
}

static std::string sb_tail_log(int nlines, size_t max_bytes = 3072) {
    std::lock_guard<std::mutex> lk(g_log_mu);
    FILE *f = fopen([sb_log_path() UTF8String], "rb");
    if (!f) return "";
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    long start = (sz > (long)max_bytes) ? sz - (long)max_bytes : 0;
    fseek(f, start, SEEK_SET);
    std::string buf;
    buf.resize((size_t)(sz - start));
    size_t got = fread(&buf[0], 1, buf.size(), f);
    buf.resize(got);
    fclose(f);
    // последние nlines строк
    int cnt = 0;
    for (size_t i = buf.size(); i > 0; i--) {
        if (buf[i - 1] == '\n') { cnt++; if (cnt > nlines) { buf.erase(0, i); break; } }
    }
    return buf;
}

// ---------------------------------------------------------------------------
// Таблица перехваченных методов (method_setImplementation, без новых селекторов)
// ---------------------------------------------------------------------------

struct SbSwz { Method m; IMP orig; };
static SbSwz g_swz[64];
static std::atomic<int> g_swz_n(0);

static IMP sb_orig_for(id obj, SEL sel) {
    Class cls = object_getClass(obj);
    Method m = class_getInstanceMethod(cls, sel);
    if (!m) return NULL;
    int n = g_swz_n.load(std::memory_order_acquire);
    for (int i = 0; i < n; i++)
        if (g_swz[i].m == m) return g_swz[i].orig;
    return NULL;
}

static void sb_record_swz(Method m, IMP orig) {
    int idx = g_swz_n.load(std::memory_order_relaxed);
    if (idx < 64) {
        g_swz[idx].m = m;
        g_swz[idx].orig = orig;
        g_swz_n.store(idx + 1, std::memory_order_release);
    }
}

// ---------------------------------------------------------------------------
// Состояние
// ---------------------------------------------------------------------------

static std::atomic<bool> g_show(false);
static std::atomic<bool> g_ui_closing(false);
static std::atomic<int> g_intro_state(0); // 0=pending, 1=playing, 2=done
static float g_intro_t = 0.0f;
static double g_init_time = 0.0;
// Задержка интро после инициализации dylib. Раньше было жёстких 3.5с — интро
// играло ещё во время splash/загрузки, до лобби. Поднято до попадания в лобби;
// точное значение подстраивается по логу "intro: firing at Xs".
#ifndef SB_INTRO_DELAY_S
#define SB_INTRO_DELAY_S 7.0f
#endif
static std::atomic<bool> g_imgui_ok(false);
static std::atomic<float> g_scale(0.0f);
static std::mutex g_render_mu;

// main-поток
static bool g_gesture_swallow = false;
static bool g_touch_down = false;
// Жест: свайп тремя пальцами вверх/вниз
static bool g_3f_tracking = false;
static CGPoint g_3f_start{0, 0};
static bool g_3f_swiped = false;
static IMP g_orig_send_event = NULL;
static std::atomic<bool> g_dismiss_gesture(false);

// диагностика (пишется в main, читается в render/UI)
static std::atomic<float> g_disp_w(0), g_disp_h(0);
static std::atomic<int> g_tex_w(0), g_tex_h(0);
static std::atomic<float> g_last_rawx(-1), g_last_rawy(-1);
static std::atomic<float> g_win_w(0), g_win_h(0);
static std::atomic<float> g_rel_x(-1), g_rel_y(-1);
static std::atomic<float> g_view_w(0), g_view_h(0);


// модули
static std::atomic<bool> g_drone(false);
static std::atomic<float> g_drone_fov(46.0f);
static std::atomic<bool> g_esp(false);
static std::atomic<bool> g_esp_lines(true);
static std::atomic<bool> g_esp_hpbar(false);   // HP-бар — отдельный тумблер, выкл по умолчанию
// Кастомизация боксов ESP. Меню (sb_page_visual) и отрисовка (sb_esp_draw) идут в
// одном render-потоке (sb_maybe_render), гонки нет — обычные глобалы.
static ImVec4 g_esp_col_box(1.00f, 0.33f, 0.55f, 1.00f);    // рамка бокса (rose)
static ImVec4 g_esp_col_corner(1.00f, 0.84f, 0.51f, 1.00f); // уголки (gold)
static float g_esp_thick = 1.6f;                            // толщина рамки
static float g_esp_scale = 1.0f;                            // размер бокса (множитель)
static ImFont *g_font_text = nullptr;
static ImFont *g_font_title = nullptr;
static id<MTLTexture> g_avatar_tex = nil;
static std::atomic<bool> g_anim_restart(false);
static bool g_saved_fov_valid = false;
static float g_saved_fov = 45.0f;
static void *g_uf_base = NULL;

// Ввод: type 0=source, 1=pos (x,y нормированы 0..1), 2=button, 3=reset pos
struct SbEv { int type; float x, y; int btn; bool down; };
static std::vector<SbEv> g_evq;
static std::mutex g_ev_mu;

// ---------------------------------------------------------------------------
// Ввод
// ---------------------------------------------------------------------------

static void sb_push_ev(const SbEv &e) {
    std::lock_guard<std::mutex> lk(g_ev_mu);
    g_evq.push_back(e);
}

static void sb_set_show(bool v) {
    if (!v && g_show.load() && g_imgui_ok.load()) {
        if (!g_ui_closing.exchange(true)) {
            g_touch_down = false;
            std::lock_guard<std::mutex> lk(g_ev_mu);
            g_evq.clear();
            sb_logf("menu CLOSE (anim)");
        }
        return;
    }
    bool old = g_show.exchange(v);
    if (old == v) return;
    g_ui_closing.store(false);
    g_touch_down = false;
    {
        std::lock_guard<std::mutex> lk(g_ev_mu);
        g_evq.clear();
    }
    if (v) g_anim_restart.store(true);
    sb_logf("menu %s", v ? "OPEN" : "CLOSE");
}

static UIWindow *sb_game_window(void) {
    UIApplication *app = [UIApplication sharedApplication];
    if (!app) return nil;
    UIWindow *best = nil;
    CGFloat best_area = 0;
    for (UIWindow *w in app.windows) {
        if (w.hidden || w.alpha < 0.01f) continue;
        CGFloat a = w.bounds.size.width * w.bounds.size.height;
        if (a > best_area) { best_area = a; best = w; }
    }
    if (!best) best = app.windows.firstObject;
    return best;
}

static UIView *sb_touch_view(UITouch *t) {
    UIWindow *w = t.window ?: sb_game_window();
    if (!w) return nil;
    UIView *v = w.rootViewController ? w.rootViewController.view : w;
    return v ?: w;
}

static void sb_capture_view(UITouch *t) {
    UIView *v = sb_touch_view(t);
    if (!v) return;
    CGSize sz = v.bounds.size;
    if (sz.width >= 32.0 && sz.height >= 32.0) {
        g_view_w.store((float)sz.width);
        g_view_h.store((float)sz.height);
    }
}

static void sb_send_event(id self, SEL _cmd, UIEvent *event) {
    IMP orig = g_orig_send_event;
    if (!orig) return;
    if (!event || event.type != UIEventTypeTouches) {
        ((void(*)(id, SEL, UIEvent *))orig)(self, _cmd, event);
        return;
    }

    NSSet<UITouch *> *all = event.allTouches;
    int active = 0;
    UITouch *first_active = nil;
    UITouch *last_ended = nil;
    for (UITouch *t in all) {
        UITouchPhase ph = t.phase;
        if (ph == UITouchPhaseEnded || ph == UITouchPhaseCancelled) {
            last_ended = t;
        } else {
            active++;
            if (!first_active) first_active = t;
        }
    }

    bool show = g_show.load();
    if (!show && g_dismiss_gesture.load()) {
        if (active == 0) { g_dismiss_gesture.store(false); g_touch_down = false; }
        return; // съедаем остаток касания после закрытия меню из GUI
    }

    if (g_gesture_swallow) {
        if (active == 0) g_gesture_swallow = false;
        return;
    }

    if (active >= 3) {
        // Свайп тремя пальцами вверх/вниз: ждём вертикального смещения, а не тапа
        UIView *v = sb_touch_view(first_active);
        CGPoint c{0, 0};
        int n = 0;
        for (UITouch *t in all) {
            UITouchPhase ph = t.phase;
            if (ph == UITouchPhaseEnded || ph == UITouchPhaseCancelled) continue;
            CGPoint p = v ? [t locationInView:v] : [t locationInView:nil];
            c.x += p.x; c.y += p.y; n++;
        }
        if (n >= 3) {
            c.x /= (float)n; c.y /= (float)n;
            if (!g_3f_tracking) {
                g_3f_tracking = true;
                g_3f_start = c;
                g_3f_swiped = false;
                sb_capture_view(first_active);
            } else if (!g_3f_swiped) {
                float dy = c.y - g_3f_start.y;
                if (dy > 40.0f || dy < -40.0f) {
                    g_3f_swiped = true;
                    g_gesture_swallow = true;
                    sb_set_show(!show);
                }
            }
        }
        return;
    } else {
        g_3f_tracking = false;
        g_3f_swiped = false;
    }

    if (show) {
        UITouch *t = first_active ?: last_ended;
        if (t) {
            UIView *v = sb_touch_view(t);
            CGPoint p = v ? [t locationInView:v] : [t locationInView:nil];
            CGSize wsz = v ? v.bounds.size : [UIScreen mainScreen].bounds.size;
            if (wsz.width <= 0.0 || wsz.height <= 0.0) wsz = CGSizeMake(1, 1);
            g_view_w.store((float)wsz.width); g_view_h.store((float)wsz.height);
            g_scale.store((float)[UIScreen mainScreen].scale);
            float nx = (float)(p.x / wsz.width);
            float ny = (float)(p.y / wsz.height);
            if (nx < 0.0f) nx = 0.0f; if (nx > 1.0f) nx = 1.0f;
            if (ny < 0.0f) ny = 0.0f; if (ny > 1.0f) ny = 1.0f;

            bool down = (first_active != nil);
            bool began = down && (first_active.phase == UITouchPhaseBegan);
            if (began && g_touch_down) { // залипшее состояние — принудительно отпускаем
                sb_push_ev(SbEv{2, 0, 0, 0, false});
                g_touch_down = false;
            }
            if (down) {
                if (!g_touch_down) {
                    g_last_rawx.store((float)p.x); g_last_rawy.store((float)p.y);
                    g_win_w.store((float)wsz.width); g_win_h.store((float)wsz.height);
                    g_rel_x.store(nx); g_rel_y.store(ny);
                    sb_logf("touch raw=%.1f,%.1f view=%.0fx%.0f rel=%.3f,%.3f",
                            (float)p.x, (float)p.y, (float)wsz.width, (float)wsz.height, nx, ny);
                    sb_push_ev(SbEv{0, 0, 0, 0, false});
                    sb_push_ev(SbEv{1, nx, ny, 0, false});
                    sb_push_ev(SbEv{2, 0, 0, 0, true});
                    g_touch_down = true;
                } else {
                    sb_push_ev(SbEv{1, nx, ny, 0, false});
                }
            } else if (g_touch_down) {
                sb_push_ev(SbEv{1, nx, ny, 0, false});
                sb_push_ev(SbEv{2, 0, 0, 0, false});
                g_touch_down = false;
            }
        }
        return; // пока меню открыто — тачи идут в ImGui, не в игру
    }

    ((void(*)(id, SEL, UIEvent *))orig)(self, _cmd, event);
}

static void sb_pump_events(void) {
    std::vector<SbEv> evs;
    {
        std::lock_guard<std::mutex> lk(g_ev_mu);
        evs.swap(g_evq);
    }
    if (evs.empty()) return;
    ImGuiIO &io = ImGui::GetIO();
    for (const SbEv &e : evs) {
        if (e.type == 0) io.AddMouseSourceEvent(ImGuiMouseSource_TouchScreen);
        else if (e.type == 1) io.AddMousePosEvent(e.x * io.DisplaySize.x, e.y * io.DisplaySize.y);
        else if (e.type == 2) io.AddMouseButtonEvent(e.btn, e.down);
        else if (e.type == 3) io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
    }
}

// Надёжные пути на момент запроса: в dyld-конструкторе NSHomeDirectory() бывает пустым.
static std::string sb_runtime_home(void) {
    @autoreleasepool {
        NSString *docs = [NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES) firstObject];
        if (docs.length) {
            std::string d = [docs UTF8String];
            const std::string suf = "/Documents";
            if (d.size() > suf.size() && d.compare(d.size() - suf.size(), suf.size(), suf) == 0)
                d.resize(d.size() - suf.size());
            return d;
        }
        NSString *h = NSHomeDirectory();
        if (h.length) return std::string([h UTF8String]);
    }
    const char *e = getenv("HOME");
    return (e && *e) ? std::string(e) : std::string();
}

static std::string sb_runtime_log_path(void) {
    @autoreleasepool {
        NSString *p = sb_log_path();
        return p.length ? std::string([p UTF8String]) : std::string();
    }
}

#include "sb_srv.inc"
#include "sb_esp.inc"
#include "sb_nick.inc"

// ---------------------------------------------------------------------------
// Main-thread тик: Drone View (Unity Camera.fieldOfView)
// ---------------------------------------------------------------------------

static void sb_find_uf_base(void) {
    if (g_uf_base) return;
    uint32_t n = _dyld_image_count();
    for (uint32_t i = 0; i < n; i++) {
        const char *nm = _dyld_get_image_name(i);
        if (nm && strstr(nm, "UnityFramework.framework/UnityFramework")) {
            g_uf_base = (void *)_dyld_get_image_header(i);
            break;
        }
    }
}

// UnityEngine.Camera RVAs (methods_rva.tsv): get_main 0x3bc495c, get_fieldOfView 0x3bc3aa4, set_fieldOfView 0x3bc3aec
#define SB_RVA_GET_MAIN     0x3bc495cull
#define SB_RVA_GET_FOV      0x3bc3aa4ull
#define SB_RVA_SET_FOV      0x3bc3aecull

static void sb_refresh_view_bounds(void) {
    UIWindow *w = sb_game_window();
    if (!w) return;
    UIView *v = w.rootViewController ? w.rootViewController.view : nil;
    CGSize sz = v ? v.bounds.size : w.bounds.size;
    if (sz.width < 32.0 || sz.height < 32.0) sz = w.bounds.size;
    if (sz.width >= 32.0 && sz.height >= 32.0) {
        g_view_w.store((float)sz.width);
        g_view_h.store((float)sz.height);
    }
}

static void sb_main_tick(void) {
    @autoreleasepool {
        // Обновляем размер вьюхи в точках каждый тик (main queue), не только по тачу.
        // Иначе до первого касания DisplaySize брался как tex/scale; при пониженном
        // рендер-масштабе игры (1645x760 вместо 2532x1170) ImGui растягивался и меню
        // открывалось "большим", а после тача (view=844x390) становилось нормальным.
        sb_refresh_view_bounds();
        sb_find_uf_base();
        if (!g_uf_base) return;
        sb_nick_tick();
        if (g_esp.load()) sb_esp_tick();
        bool on = g_drone.load();
        if (!on && !g_saved_fov_valid) return;
        void *cam = ((void *(*)(void))((char *)g_uf_base + SB_RVA_GET_MAIN))();
        if (!cam) return;
        if (on) {
            if (!g_saved_fov_valid) {
                float cur = ((float (*)(void *))((char *)g_uf_base + SB_RVA_GET_FOV))(cam);
                if (cur > 1.0f && cur < 179.0f) { g_saved_fov = cur; g_saved_fov_valid = true; }
            }
            ((void (*)(void *, float))((char *)g_uf_base + SB_RVA_SET_FOV))(cam, g_drone_fov.load());
        } else {
            ((void (*)(void *, float))((char *)g_uf_base + SB_RVA_SET_FOV))(cam, g_saved_fov);
            g_saved_fov_valid = false;
        }
    }
}

static void sb_start_ticker(void) {
    static dispatch_source_t timer = NULL;
    if (timer) return;
    dispatch_queue_t q = dispatch_get_main_queue();
    timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, q);
    dispatch_source_set_timer(timer, dispatch_time(DISPATCH_TIME_NOW, 0), 33ull * NSEC_PER_MSEC, 10ull * NSEC_PER_MSEC);
    dispatch_source_set_event_handler(timer, ^{ sb_main_tick(); });
    dispatch_resume(timer);
    sb_logf("main ticker: started (dispatch timer 30Hz)");
}

// ---------------------------------------------------------------------------
// ImGui
// ---------------------------------------------------------------------------

static void sb_draw_ui(void);

static void sb_init_imgui(id<MTLDevice> dev_hint = nil) {
    if (g_imgui_ok.load()) return;
    @autoreleasepool {
        id<MTLDevice> dev = dev_hint ?: MTLCreateSystemDefaultDevice();
        if (!dev) { sb_logf("imgui init: Metal device = nil"); return; }
        IMGUI_CHECKVERSION();
        ImGui::CreateContext();
        ImGuiIO &io = ImGui::GetIO();
        io.IniFilename = NULL;
        io.LogFilename = NULL;
        io.ConfigFlags |= ImGuiConfigFlags_IsTouchScreen;
        ImGui::StyleColorsDark();
        ImGuiStyle &st = ImGui::GetStyle();
        st.WindowRounding = 8.0f;  st.WindowBorderSize = 1.0f;
        st.ChildRounding = 6.0f;   st.ChildBorderSize = 0.0f;
        st.FrameRounding = 5.0f;   st.GrabRounding = 5.0f;
        st.PopupRounding = 6.0f;   st.ScrollbarRounding = 3.0f; st.ScrollbarSize = 5.0f;
        st.WindowPadding = ImVec2(0, 0);
        st.FramePadding = ImVec2(10, 5);
        st.ItemSpacing = ImVec2(8, 6);
        st.ItemInnerSpacing = ImVec2(6, 5);
        st.IndentSpacing = 14.0f;
        ImVec4 *c = st.Colors;
        c[ImGuiCol_Text]                 = ImVec4(0.941f, 0.957f, 0.980f, 1.00f); // #F0F4FA
        c[ImGuiCol_TextDisabled]         = ImVec4(0.322f, 0.376f, 0.459f, 1.00f); // #526075
        c[ImGuiCol_WindowBg]             = ImVec4(0.031f, 0.047f, 0.071f, 0.975f);// #080C12 (Neverlose dark)
        c[ImGuiCol_ChildBg]              = ImVec4(0.000f, 0.000f, 0.000f, 0.000f);
        c[ImGuiCol_PopupBg]              = ImVec4(0.055f, 0.078f, 0.122f, 0.980f);// #0E141F
        c[ImGuiCol_Border]               = ImVec4(0.106f, 0.149f, 0.220f, 1.000f);// #1B2638
        c[ImGuiCol_TitleBg]              = ImVec4(0.020f, 0.031f, 0.051f, 1.00f);
        c[ImGuiCol_TitleBgActive]        = ImVec4(0.031f, 0.047f, 0.071f, 1.00f);
        c[ImGuiCol_FrameBg]              = ImVec4(0.075f, 0.106f, 0.161f, 0.950f);// #131B29
        c[ImGuiCol_FrameBgHovered]       = ImVec4(0.102f, 0.145f, 0.220f, 1.000f);
        c[ImGuiCol_FrameBgActive]        = ImVec4(0.129f, 0.184f, 0.278f, 1.000f);
        c[ImGuiCol_Button]               = ImVec4(0.075f, 0.106f, 0.161f, 0.950f);
        c[ImGuiCol_ButtonHovered]        = ImVec4(0.169f, 0.639f, 1.000f, 0.250f);
        c[ImGuiCol_ButtonActive]         = ImVec4(0.169f, 0.639f, 1.000f, 0.450f);
        c[ImGuiCol_Header]               = ImVec4(0.169f, 0.639f, 1.000f, 0.220f);
        c[ImGuiCol_HeaderHovered]        = ImVec4(0.169f, 0.639f, 1.000f, 0.350f);
        c[ImGuiCol_HeaderActive]         = ImVec4(0.169f, 0.639f, 1.000f, 0.500f);
        c[ImGuiCol_CheckMark]            = ImVec4(0.169f, 0.639f, 1.000f, 1.000f);// #2BA3FF
        c[ImGuiCol_SliderGrab]           = ImVec4(0.169f, 0.639f, 1.000f, 1.000f);
        c[ImGuiCol_SliderGrabActive]     = ImVec4(0.400f, 0.761f, 1.000f, 1.000f);
        c[ImGuiCol_Separator]            = ImVec4(0.106f, 0.149f, 0.220f, 1.000f);
        c[ImGuiCol_ScrollbarBg]          = ImVec4(0.024f, 0.035f, 0.059f, 0.600f);
        c[ImGuiCol_ScrollbarGrab]        = ImVec4(0.169f, 0.639f, 1.000f, 0.450f);
        c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.400f, 0.761f, 1.000f, 0.70f);
        c[ImGuiCol_ScrollbarGrabActive]  = ImVec4(0.400f, 0.761f, 1.000f, 0.90f);

        if (!ImGui_ImplMetal_Init(dev)) { sb_logf("imgui init: ImGui_ImplMetal_Init FAILED"); return; }
        {
            MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm
                                                                                          width:sb_avatar_w
                                                                                         height:sb_avatar_h
                                                                                      mipmapped:NO];
            td.usage = MTLTextureUsageShaderRead;
            g_avatar_tex = [dev newTextureWithDescriptor:td];
            if (g_avatar_tex) {
                [g_avatar_tex replaceRegion:MTLRegionMake2D(0, 0, sb_avatar_w, sb_avatar_h)
                                mipmapLevel:0
                                  withBytes:sb_avatar_rgba
                                bytesPerRow:sb_avatar_w * 4];
            }
        }
        ImFontConfig cfg;
        cfg.FontDataOwnedByAtlas = false;
        const ImWchar *ranges = io.Fonts->GetGlyphRangesCyrillic();
        g_font_text = io.Fonts->AddFontFromMemoryTTF((void *)sb_font_data, (int)sb_font_size, 13.5f, &cfg, ranges);
        g_font_title = io.Fonts->AddFontFromMemoryTTF((void *)sb_font_data, (int)sb_font_size, 17.0f, &cfg, ranges);
        sb_logf("imgui init: device=%s font=%s title=%s", [[dev name] UTF8String],
                g_font_text ? "ok" : "FAILED", g_font_title ? "ok" : "FAILED");
        g_imgui_ok.store(true);
    }
}

// ---------------------------------------------------------------------------
// Страницы меню
// ---------------------------------------------------------------------------

static const ImVec4 SB_CYAN   = ImVec4(0.169f, 0.639f, 1.000f, 1.00f); // #2BA3FF Neverlose accent
static const ImVec4 SB_CYAN2  = ImVec4(0.400f, 0.761f, 1.000f, 1.00f); // #66C2FF bright accent
static const ImVec4 SB_GOLD   = ImVec4(1.000f, 0.830f, 0.450f, 1.00f); // #FFD373
static const ImVec4 SB_ROSE   = ImVec4(1.000f, 0.420f, 0.620f, 1.00f); // #FF6B9E
static const ImVec4 SB_MINT   = ImVec4(0.300f, 0.900f, 0.680f, 1.00f); // #4CE6AD online dot
static const ImVec4 SB_TEXT   = ImVec4(0.941f, 0.957f, 0.980f, 1.00f); // #F0F4FA body
static const ImVec4 SB_DIM    = ImVec4(0.557f, 0.608f, 0.682f, 1.00f); // #8E9BAE secondary
static const ImVec4 SB_FAINT  = ImVec4(0.322f, 0.376f, 0.459f, 1.00f); // #526075 micro

static float sb_ease_out(float t) { float u = 1.0f - t; return 1.0f - u * u * u; }
static float sb_ease_out_quint(float t) { float u = 1.0f - t; return 1.0f - u * u * u * u * u; }
static float sb_ease_in_cubic(float t)  { return t * t * t; }
static float sb_ease_out_back(float t)  { const float c1 = 1.70158f, c3 = c1 + 1.0f, u = t - 1.0f;
                                          return 1.0f + c3 * u * u * u + c1 * u * u; }

// 4-point celestial star with optional glow halo and rotation
static void sb_draw_star(ImDrawList *dl, ImVec2 c, float r, ImU32 col, float glow_a = 0.0f, float rot = 0.0f) {
    if (glow_a > 0.001f) {
        int g = (int)(glow_a * 255.0f); if (g > 255) g = 255;
        dl->AddCircleFilled(c, r * 2.4f, IM_COL32(43, 163, 255, (int)(g * 0.25f)), 24);
        dl->AddCircleFilled(c, r * 1.45f, IM_COL32(102, 194, 255, (int)(g * 0.65f)), 24);
    }
    float w = r * 0.30f;
    float ca = cosf(rot), sa = sinf(rot);
    auto pt = [&](float lx, float ly) {
        return ImVec2(c.x + lx * ca - ly * sa, c.y + lx * sa + ly * ca);
    };
    ImVec2 top = pt(0, -r), bot = pt(0, r), lft = pt(-r, 0), rgt = pt(r, 0);
    ImVec2 nw = pt(-w, -w), ne = pt(w, -w), se = pt(w, w), sw = pt(-w, w);
    dl->AddTriangleFilled(top, ne, nw, col);
    dl->AddTriangleFilled(rgt, se, ne, col);
    dl->AddTriangleFilled(bot, sw, se, col);
    dl->AddTriangleFilled(lft, nw, sw, col);
    dl->AddQuadFilled(nw, ne, se, sw, col);
    if (r >= 4.0f)
        dl->AddCircleFilled(c, r * 0.18f, IM_COL32(255, 255, 255, 230), 10);
}

// Little orbiting star around a point
static void sb_orbit_star(ImDrawList *dl, ImVec2 c, float s, float t, float speed = 1.2f) {
    float a = t * speed, rr = s * 1.85f;
    ImVec2 p(c.x + cosf(a) * rr, c.y + sinf(a) * rr * 0.58f);
    float tw = 0.55f + 0.45f * sinf(t * 3.0f + a * 2.0f);
    ImU32 col = IM_COL32(160, 225, 255, (int)(tw * 230.0f));
    dl->AddLine(ImVec2(p.x - 2.6f, p.y), ImVec2(p.x + 2.6f, p.y), col, 1.0f);
    dl->AddLine(ImVec2(p.x, p.y - 2.6f), ImVec2(p.x, p.y + 2.6f), col, 1.0f);
    dl->AddCircleFilled(p, 1.0f, IM_COL32(255, 255, 255, (int)(tw * 255.0f)), 6);
}

// Hairline divider with a Neverlose cyan highlight sweeping across every ~4.5s
static void sb_shimmer(ImDrawList *dl, float x0, float x1, float y, float t) {
    dl->AddLine(ImVec2(x0, y), ImVec2(x1, y), IM_COL32(27, 38, 56, 220), 1.0f);
    float len = x1 - x0, hl = 64.0f;
    float cyc = fmodf(t / 4.5f, 1.0f);
    if (cyc > 0.75f) return;
    float x = x0 - hl + (cyc / 0.75f) * (len + 2.0f * hl);
    const int N = 10;
    for (int i = 0; i < N; i++) {
        float f = i / (float)(N - 1);
        float a = sinf(f * 3.14159f) * 110.0f;
        float sx = x + f * hl;
        dl->AddLine(ImVec2(sx, y), ImVec2(sx + hl / N + 1.0f, y), IM_COL32(43, 163, 255, (int)a), 1.0f);
    }
}

// Neverlose-style groupbox card
static void sb_group_begin(const char *title, const char *id, float w = 0.0f, float h = 0.0f) {
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.055f, 0.078f, 0.122f, 0.96f)); // #0E141F
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.106f, 0.149f, 0.220f, 1.00f));  // #1B2638
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 6.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10, 8));
    ImGui::BeginChild(id, ImVec2(w, h), ImGuiChildFlags_Borders | (h <= 0.0f ? ImGuiChildFlags_AutoResizeY : 0));
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetWindowPos();
    float ww = ImGui::GetWindowWidth();
    dl->AddLine(ImVec2(p.x + 1, p.y + 24), ImVec2(p.x + ww - 1, p.y + 24), IM_COL32(27, 38, 56, 255), 1.0f);
    dl->AddLine(ImVec2(p.x + 10, p.y + 24), ImVec2(p.x + 42, p.y + 24), IM_COL32(43, 163, 255, 220), 1.5f);
    if (g_font_text) ImGui::PushFont(g_font_text, 11.0f);
    ImGui::TextColored(SB_DIM, "%s", title);
    if (g_font_text) ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, 4));
}

static void sb_group_end(void) {
    ImGui::EndChild();
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor(2);
}

// Section header inside groupbox
static void sb_section(const char *name) {
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddCircleFilled(
        ImVec2(p.x + 3.0f, p.y + 6.5f), 2.0f, ImGui::GetColorU32(SB_CYAN), 8);
    std::string spaced;
    for (const char *c = name; *c; ++c) {
        if (c != name) spaced += ' ';
        spaced += (char)toupper((unsigned char)*c);
    }
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 10.0f);
    if (g_font_text) ImGui::PushFont(g_font_text, 10.5f);
    ImGui::TextColored(SB_FAINT, "%s", spaced.c_str());
    if (g_font_text) ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, 2));
}

// Spring-animated toggle with Neverlose cyan track and tiny star inside knob
struct SbSwState { float pos = 0.0f, vel = 0.0f; };

static bool sb_toggle2(const char *label, const char *id, bool *v, SbSwState *st) {
    ImGuiIO &io = ImGui::GetIO();
    float dt = std::min(io.DeltaTime, 1.0f / 30.0f);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 pos = ImGui::GetCursorScreenPos();
    const float h = 20.0f, w = 38.0f, gap = 9.0f;
    ImVec2 lsz = ImGui::CalcTextSize(label);
    float row_h = std::max(h, lsz.y) + 6.0f;
    ImGui::InvisibleButton(id, ImVec2(w + gap + lsz.x + 6.0f, row_h));
    bool clicked = ImGui::IsItemClicked();
    bool hovered = ImGui::IsItemHovered();
    if (clicked) *v = !*v;

    float target = *v ? 1.0f : 0.0f;
    st->vel += (target - st->pos) * 280.0f * dt;
    st->pos += st->vel * dt;
    st->vel *= expf(-24.0f * dt);
    float t = st->pos;
    float tc = fmaxf(-0.10f, fminf(1.10f, t));
    float tm = fmaxf(0.0f, fminf(1.0f, t));

    float top = pos.y + (row_h - h) * 0.5f;
    ImVec2 tl(pos.x, top), br(pos.x + w, top + h);
    if (tm > 0.02f) {
        ImVec4 tr(0.09f + (0.169f - 0.09f) * tm, 0.22f + (0.639f - 0.22f) * tm,
                  0.38f + (1.000f - 0.38f) * tm, 0.95f);
        dl->AddRectFilled(tl, br, ImGui::GetColorU32(tr), h * 0.5f);
        dl->AddLine(ImVec2(tl.x + 7, tl.y + 1.2f), ImVec2(br.x - 7, tl.y + 1.2f), IM_COL32(255, 255, 255, 36), 1.0f);
    } else {
        dl->AddRectFilled(tl, br, IM_COL32(19, 27, 41, 245), h * 0.5f);
        dl->AddRect(tl, br, IM_COL32(43, 163, 255, hovered ? 120 : 55), h * 0.5f, 0, 1.0f);
    }
    float kx = pos.x + h * 0.5f + tc * (w - h);
    float tnow = (float)ImGui::GetTime();
    if (*v)
        dl->AddCircleFilled(ImVec2(kx, top + h * 0.5f), 11.5f,
            IM_COL32(43, 163, 255, (int)((0.18f + 0.05f * sinf(tnow * 8.0f)) * 255.0f)), 20);
    dl->AddCircleFilled(ImVec2(kx, top + h * 0.5f + 0.8f), 7.8f, IM_COL32(0, 0, 0, 80), 20);
    dl->AddCircleFilled(ImVec2(kx, top + h * 0.5f), 7.8f, IM_COL32(242, 247, 255, 250), 20);
    if (tm > 0.80f)
        sb_draw_star(dl, ImVec2(kx, top + h * 0.5f), 4.0f,
                     IM_COL32(43, 163, 255, (int)(255.0f * (tm - 0.80f) / 0.20f)), 0.0f);
    ImVec4 tc2(SB_DIM.x + (SB_TEXT.x - SB_DIM.x) * tm, SB_DIM.y + (SB_TEXT.y - SB_DIM.y) * tm,
               SB_DIM.z + (SB_TEXT.z - SB_DIM.z) * tm, 1.0f);
    if (hovered) { tc2.x = fminf(1.0f, tc2.x + 0.1f); tc2.y = fminf(1.0f, tc2.y + 0.1f); tc2.z = fminf(1.0f, tc2.z + 0.1f); }
    dl->AddText(ImVec2(pos.x + w + gap, pos.y + (row_h - lsz.y) * 0.5f), ImGui::GetColorU32(tc2), label);
    return clicked;
}

// Custom Neverlose hairline cyan slider
static bool sb_slider(const char *id, float *v, float lo, float hi,
                      const char *fmt, float width = 125.0f, const char *label = nullptr) {
    ImGuiIO &io = ImGui::GetIO();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 row = ImGui::GetCursorScreenPos();
    if (label) {
        if (g_font_text) ImGui::PushFont(g_font_text, 11.0f);
        ImGui::TextColored(SB_DIM, "%s", label);
        if (g_font_text) ImGui::PopFont();
        ImGui::SameLine(0, 8);
        row = ImGui::GetCursorScreenPos();
    }
    float fr = (*v - lo) / (hi - lo);
    if (fr < 0.0f) fr = 0.0f;
    if (fr > 1.0f) fr = 1.0f;
    ImGui::InvisibleButton(id, ImVec2(width, 20.0f));
    bool act = ImGui::IsItemActive(), hov = ImGui::IsItemHovered();
    bool ch = false;
    if (act) {
        float nt = fmaxf(0.0f, fminf(1.0f, (io.MousePos.x - row.x) / width));
        float nv = lo + (hi - lo) * nt;
        if (nv != *v) { *v = nv; ch = true; fr = nt; }
    }
    ImVec2 p0(row.x, row.y + 8.0f), p1(row.x + width, row.y + 12.0f);
    dl->AddRectFilled(p0, p1, IM_COL32(19, 27, 41, 240), 2.0f);
    dl->AddRect(p0, p1, IM_COL32(43, 163, 255, (hov || act) ? 105 : 48), 2.0f, 0, 1.0f);
    float fx = row.x + width * fr;
    if (fr > 0.01f) {
        ImVec4 fc(0.169f + (0.40f - 0.169f) * fr, 0.639f + (0.76f - 0.639f) * fr, 1.0f, 0.95f);
        dl->AddRectFilled(p0, ImVec2(fx, p1.y), ImGui::GetColorU32(fc), 2.0f);
    }
    float gy = row.y + 10.0f;
    dl->AddCircleFilled(ImVec2(fx, gy), act ? 10.5f : 9.0f, IM_COL32(43, 163, 255, act ? 130 : 72), 20);
    dl->AddCircleFilled(ImVec2(fx, gy), 6.2f, IM_COL32(242, 247, 255, 250), 20);
    dl->AddCircle(ImVec2(fx, gy), 6.2f, IM_COL32(43, 163, 255, 230), 20, 1.4f);
    char buf[32];
    snprintf(buf, sizeof(buf), fmt, *v);
    if (g_font_text) ImGui::PushFont(g_font_text, 11.0f);
    ImVec2 vsz = ImGui::CalcTextSize(buf);
    dl->AddText(ImVec2(row.x + width + 8.0f, gy - vsz.y * 0.5f), ImGui::GetColorU32(SB_CYAN2), buf);
    if (g_font_text) ImGui::PopFont();
    return ch || act;
}

// Color swatch + popup picker
static void sb_color(const char *label, const char *id, ImVec4 *col) {
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    const float sz = 18.0f;
    ImVec2 lsz = ImGui::CalcTextSize(label);
    ImGui::InvisibleButton(id, ImVec2(sz + 7.0f + lsz.x + 4.0f, sz));
    bool hov = ImGui::IsItemHovered();
    if (ImGui::IsItemClicked()) ImGui::OpenPopup(id);
    dl->AddRectFilled(p, ImVec2(p.x + sz, p.y + sz), ImGui::GetColorU32(*col), 4.0f);
    dl->AddRect(p, ImVec2(p.x + sz, p.y + sz), IM_COL32(255, 255, 255, hov ? 140 : 55), 4.0f, 0, 1.0f);
    dl->AddText(ImVec2(p.x + sz + 7.0f, p.y + (sz - lsz.y) * 0.5f),
                ImGui::GetColorU32(hov ? SB_CYAN2 : SB_TEXT), label);
    if (ImGui::BeginPopup(id)) {
        ImGui::SetNextItemWidth(160.0f);
        ImGui::ColorEdit3("##ce", (float *)col, ImGuiColorEditFlags_NoAlpha);
        ImGui::EndPopup();
    }
}

// Collapsible section header with animated chevron
static bool sb_section_head(const char *label, const char *id, bool *open, float *anim) {
    ImGuiIO &io = ImGui::GetIO();
    float dt = std::min(io.DeltaTime, 0.05f);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 lsz = ImGui::CalcTextSize(label);
    float row_h = 22.0f;
    ImGui::InvisibleButton(id, ImVec2(lsz.x + 28.0f, row_h));
    bool hov = ImGui::IsItemHovered();
    if (ImGui::IsItemClicked()) *open = !*open;
    *anim += ((*open ? 1.0f : 0.0f) - *anim) * std::min(1.0f, dt * 14.0f);
    float a = *anim;
    ImVec4 col = *open ? SB_TEXT : (hov ? SB_CYAN2 : SB_DIM);
    ImU32 ucol = ImGui::GetColorU32(col);
    ImVec2 V(p.x + 7.0f, p.y + 11.0f);
    auto LERP = [](float a_, float b_, float t_) { return a_ + (b_ - a_) * t_; };
    ImVec2 Va(V.x + LERP(5.0f, -4.0f, a), V.y + LERP(-3.5f, 4.5f, a));
    ImVec2 Vb(V.x + LERP(5.0f,  4.0f, a), V.y + LERP( 3.5f, 4.5f, a));
    dl->AddLine(V, Va, ucol, 1.6f);
    dl->AddLine(V, Vb, ucol, 1.6f);
    dl->AddText(ImVec2(p.x + 18.0f, p.y + (row_h - lsz.y) * 0.5f), ucol, label);
    return *open;
}

static void sb_page_visual(void) {
    static SbSwState an_drone, an_esp, an_lines{1.0f, 0.0f}, an_hpbar;
    static bool box_style_open = false;
    static float an_box_style = 0.0f;

    float avail_w = ImGui::GetContentRegionAvail().x;
    bool two_col = (avail_w >= 310.0f);
    float col_w = two_col ? (avail_w - 8.0f) * 0.5f : 0.0f;

    sb_group_begin("CAMERA", "##grp_cam", col_w, 0.0f);
    bool drone = g_drone.load();
    if (sb_toggle2("Drone View", "tg_drone", &drone, &an_drone)) {
        g_drone.store(drone);
        sb_logf("drone: %s fov=%.0f", drone ? "on" : "off", g_drone_fov.load());
    }
    if (drone) {
        float fov = g_drone_fov.load();
        if (sb_slider("##sb_fov", &fov, 20.0f, 100.0f, "%.0f", two_col ? 92.0f : 130.0f, "FOV"))
            g_drone_fov.store(fov);
    }
    sb_group_end();

    if (two_col) ImGui::SameLine(0, 8.0f);

    sb_group_begin("HEROES ESP", "##grp_esp", col_w, 0.0f);
    bool esp = g_esp.load();
    if (sb_toggle2("Enable ESP", "tg_esp", &esp, &an_esp)) {
        g_esp.store(esp);
        sb_esp_reset();
        sb_logf("esp: %s", esp ? "on" : "off");
    }
    if (esp) {
        bool lines = g_esp_lines.load();
        if (sb_toggle2("Snaplines", "tg_esp_lines", &lines, &an_lines)) {
            g_esp_lines.store(lines);
            sb_logf("esp: lines %s", lines ? "on" : "off");
        }
        bool hpbar = g_esp_hpbar.load();
        if (sb_toggle2("Health Bar", "tg_esp_hpbar", &hpbar, &an_hpbar)) {
            g_esp_hpbar.store(hpbar);
            sb_logf("esp: hpbar %s", hpbar ? "on" : "off");
        }
        if (sb_section_head("Box style", "##sb_bs", &box_style_open, &an_box_style)) {
            ImGui::Indent(8.0f);
            sb_color("Box", "##sb_ecb", &g_esp_col_box);
            ImGui::SameLine(0, 10);
            sb_color("Corner", "##sb_ecc", &g_esp_col_corner);
            sb_slider("##sb_et", &g_esp_thick, 1.0f, 5.0f, "%.1f", two_col ? 84.0f : 120.0f, "thick");
            sb_slider("##sb_es", &g_esp_scale, 0.5f, 2.0f, "x%.2f", two_col ? 84.0f : 120.0f, "size");
            ImGui::Unindent(8.0f);
        }
    }
    sb_group_end();
}

static void sb_page_skins(void) {
    float t = (float)ImGui::GetTime();
    float pulse = 1.0f + 0.08f * sinf(t * 4.0f);
    float glow = 0.45f + 0.35f * sinf(t * 2.0f);
    sb_group_begin("SKIN CHANGER", "##grp_skins", 0.0f, 0.0f);
    ImVec2 c = ImGui::GetCursorScreenPos();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 sc(c.x + 22.0f, c.y + 20.0f);
    sb_draw_star(dl, sc, 12.0f * pulse, ImGui::GetColorU32(SB_CYAN2), glow, t * 0.2f);
    sb_orbit_star(dl, sc, 11.0f * pulse, t);
    ImGui::Dummy(ImVec2(46.0f, 40.0f));
    ImGui::SameLine(54.0f);
    ImGui::BeginGroup();
    if (g_font_title) ImGui::PushFont(g_font_title, 16.5f);
    ImGui::TextColored(SB_TEXT, "Vessel of Pride");
    if (g_font_title) ImGui::PopFont();
    ImGui::TextColored(SB_CYAN2, "Benedetta · skin08");
    ImGui::EndGroup();
    ImGui::Spacing();
    ImGui::TextColored(SB_DIM, "Hero bundles replaced with Vessel of Pride.");
    sb_group_end();
}

struct SbFile { std::string name; long long size; };
static std::vector<SbFile> g_files;
static bool g_files_loaded = false;

static void sb_reload_files(void) {
    g_files.clear();
    NSString *docs = [NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES) firstObject];
    NSFileManager *fm = [NSFileManager defaultManager];
    NSArray *items = [fm contentsOfDirectoryAtPath:docs error:nil];
    for (NSString *item in items) {
        NSString *p = [docs stringByAppendingPathComponent:item];
        NSDictionary *at = [fm attributesOfItemAtPath:p error:nil];
        g_files.push_back({[item UTF8String], (long long)[at fileSize]});
    }
    std::sort(g_files.begin(), g_files.end(), [](const SbFile &a, const SbFile &b) { return a.name < b.name; });
    g_files_loaded = true;
}

static void sb_page_files(void) {
    if (!g_files_loaded) sb_reload_files();
    sb_section("Container");
    if (ImGui::SmallButton("Refresh##sb_files")) sb_reload_files();
    ImGui::SameLine();
    ImGui::TextColored(SB_DIM, "Documents (%zu)", g_files.size());
    if (ImGui::BeginChild("##sb_files", ImVec2(0, 82), ImGuiChildFlags_Borders)) {
        for (const SbFile &e : g_files)
            ImGui::Text("%s  —  %lld B", e.name.c_str(), e.size);
        if (g_files.empty()) ImGui::TextDisabled("empty");
    }
    ImGui::EndChild();
}

static void sb_page_debug(void) {
    sb_section("Server");
    ImGui::Text("http://%s:%d  (sb:celestia)", g_ip, SB_SRV_PORT);
    float fbw = g_disp_w.load() > 0.0f ? (float)g_tex_w.load() / g_disp_w.load() : 0.0f;
    float fbh = g_disp_h.load() > 0.0f ? (float)g_tex_h.load() / g_disp_h.load() : 0.0f;
    ImGui::TextColored(SB_DIM, "disp %.0fx%.0f  tex %dx%d  fb %.2fx%.2f",
                       g_disp_w.load(), g_disp_h.load(), g_tex_w.load(), g_tex_h.load(), fbw, fbh);
    ImGui::TextColored(SB_DIM, "tap %.1f,%.1f  view %.0fx%.0f",
                       g_last_rawx.load(), g_last_rawy.load(), g_win_w.load(), g_win_h.load());
    static std::string tail;
    static double last = -10.0;
    double now = ImGui::GetTime();
    if (now - last > 0.5) { tail = sb_tail_log(4); last = now; }
    if (ImGui::BeginChild("##sb_log", ImVec2(0, 48), ImGuiChildFlags_Borders)) {
        ImGui::TextUnformatted(tail.c_str());
    }
    ImGui::EndChild();
}

// ---------------------------------------------------------------------------
// Identity: custom nickname, color, hide own name
// ---------------------------------------------------------------------------
static bool g_nick_kb_upper = false;

static void sb_nick_key_append(const char *s) {
    std::lock_guard<std::mutex> lk(g_nick_mu);
    if (g_nick_text.size() + strlen(s) > SB_NICK_MAX_LEN) return;
    g_nick_text += s;
    g_nick_dirty.store(true);
}

static void sb_nick_key_backspace(void) {
    std::lock_guard<std::mutex> lk(g_nick_mu);
    if (!g_nick_text.empty()) g_nick_text.pop_back();
    g_nick_dirty.store(true);
}

static bool sb_nick_kbtn(const char *label, float w, float h = 21.0f) {
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 5.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 3.0f));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.075f, 0.106f, 0.161f, 0.96f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.12f, 0.28f, 0.48f, 0.96f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.169f, 0.639f, 1.0f, 0.95f));
    ImGui::PushStyleColor(ImGuiCol_Text, SB_TEXT);
    bool r = ImGui::Button(label, ImVec2(w, h));
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar(2);
    return r;
}

static void sb_page_identity(void) {
    static SbSwState an_on, an_hide, an_col, an_rb;
    sb_group_begin("NICKNAME", "##grp_nick", 0.0f, 0.0f);

    bool on = g_nick_on.load();
    if (sb_toggle2("Custom Nickname", "tg_nick_on", &on, &an_on)) {
        g_nick_on.store(on);
        g_nick_dirty.store(true);
        sb_nick_persist();
        sb_logf("nick: %s", on ? "on" : "off");
    }
    if (!on) {
        ImGui::TextColored(SB_DIM, "Set your own nickname and color. Client-side only.");
        sb_group_end();
        return;
    }

    bool hide = g_nick_hide.load();
    if (sb_toggle2("Hide My Name", "tg_nick_hide", &hide, &an_hide)) {
        g_nick_hide.store(hide);
        g_nick_dirty.store(true);
        sb_nick_persist();
        sb_logf("nick: hide %s", hide ? "on" : "off");
    }

    if (hide) {
        ImGui::TextColored(SB_DIM, "Your name is replaced with an invisible string.");
        sb_group_end();
        return;
    }

    std::string nm;
    { std::lock_guard<std::mutex> lk(g_nick_mu); nm = g_nick_text; }
    bool color_on = g_nick_color_on.load();
    bool rainbow = g_nick_rainbow.load();
    uint32_t rgb = g_nick_rgb.load() & 0xFFFFFFu;

    // Preview / input box
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    float bw = ImGui::GetContentRegionAvail().x;
    const float bh = 26.0f;
    dl->AddRectFilled(p, ImVec2(p.x + bw, p.y + bh), IM_COL32(12, 18, 28, 245), 6.0f);
    dl->AddRect(p, ImVec2(p.x + bw, p.y + bh), IM_COL32(43, 163, 255, 110), 6.0f, 0, 1.0f);
    ImGui::Dummy(ImVec2(bw, bh));
    ImVec2 tp(p.x + 9.0f, p.y + (bh - ImGui::GetFontSize()) * 0.5f);
    if (nm.empty()) {
        dl->AddText(tp, ImGui::GetColorU32(SB_FAINT), "type a nickname below...");
    } else if (!color_on) {
        dl->AddText(tp, ImGui::GetColorU32(SB_TEXT), nm.c_str());
    } else if (rainbow) {
        float hue = 0.0f;
        for (size_t i = 0; i < nm.size(); i++) {
            uint32_t c = 0; sb_nick_hsv(&c, hue);
            char ch[2] = { nm[i], 0 };
            dl->AddText(tp, IM_COL32((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF, 255), ch);
            float cw = ImGui::CalcTextSize(ch).x;
            tp.x += cw;
            hue += 27.0f; if (hue >= 360.0f) hue -= 360.0f;
        }
    } else {
        dl->AddText(tp, IM_COL32((rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF, 255), nm.c_str());
    }
    // blinking caret
    if (nm.size() < SB_NICK_MAX_LEN && fmodf((float)ImGui::GetTime(), 1.0f) < 0.55f) {
        ImVec2 csz = ImGui::CalcTextSize(nm.c_str());
        dl->AddRectFilled(ImVec2(tp.x + csz.x + 1.0f, p.y + 6.0f), ImVec2(tp.x + csz.x + 2.4f, p.y + bh - 6.0f),
                          ImGui::GetColorU32(SB_CYAN2));
    }

    // On-screen keyboard (10 columns)
    float avail = bw;
    float gap = 3.0f;
    float kw = floorf((avail - gap * 9.0f) / 10.0f);
    if (kw < 20.0f) kw = 20.0f;
    int len = (int)nm.size();

    auto key = [&](const char *lbl, const char *ins, float wmul = 1.0f) {
        bool r = sb_nick_kbtn(lbl, kw * wmul + gap * (wmul - 1.0f));
        if (r && ins) {
            sb_nick_key_append(ins);
            if (ins[0] && isalpha((unsigned char)ins[0])) g_nick_kb_upper = false;
        }
        return r;
    };
    auto letter_row = [&](const char *letters) {
        for (int i = 0; letters[i]; i++) {
            if (i) ImGui::SameLine(0, gap);
            char c = letters[i];
            if (g_nick_kb_upper) c = (char)toupper((unsigned char)c);
            char s[2] = { c, 0 };
            key(s, s);
        }
    };

    letter_row("qwertyuiop");
    ImGui::NewLine();
    letter_row("asdfghjkl");
    ImGui::SameLine(0, gap);
    if (sb_nick_kbtn("<", kw)) sb_nick_key_backspace();
    ImGui::NewLine();
    if (sb_nick_kbtn("AB", kw)) g_nick_kb_upper = !g_nick_kb_upper;
    ImGui::SameLine(0, gap);
    for (int i = 0; i < 7; i++) {
        if (i) ImGui::SameLine(0, gap);
        char c = "zxcvbnm"[i];
        if (g_nick_kb_upper) c = (char)toupper((unsigned char)c);
        char s[2] = { c, 0 };
        key(s, s);
    }
    ImGui::SameLine(0, gap);
    if (sb_nick_kbtn("space", kw * 2.0f + gap)) sb_nick_key_append(" ");
    ImGui::NewLine();
    for (int i = 0; i <= 9; i++) {
        if (i) ImGui::SameLine(0, gap);
        char d[2] = { (char)('0' + i), 0 };
        key(d, d);
    }
    ImGui::NewLine();
    const char *sym[4] = { "_", "-", ".", "@" };
    for (int i = 0; i < 4; i++) {
        if (i) ImGui::SameLine(0, gap);
        key(sym[i], sym[i]);
    }
    ImGui::SameLine(0, gap);
    if (sb_nick_kbtn("CLEAR", kw * 3.0f + gap * 2.0f)) {
        std::lock_guard<std::mutex> lk(g_nick_mu);
        g_nick_text.clear();
        g_nick_dirty.store(true);
    }
    (void)len;

    ImGui::Dummy(ImVec2(0, 1));

    // Color row
    bool c_on = g_nick_color_on.load();
    if (sb_toggle2("Color", "tg_nick_col", &c_on, &an_col)) {
        g_nick_color_on.store(c_on);
        g_nick_dirty.store(true);
        sb_nick_persist();
    }
    if (c_on) {
        bool rb = g_nick_rainbow.load();
        if (sb_toggle2("Rainbow", "tg_nick_rb", &rb, &an_rb)) {
            g_nick_rainbow.store(rb);
            g_nick_dirty.store(true);
            sb_nick_persist();
        }
        if (!rb) {
            static const uint32_t kPal[] = {
                0xFF6B9E, 0x7A4DFF, 0x2BA3FF, 0x4CE6AD,
                0xFFD166, 0xFF8A5C, 0xF0F4FA, 0xFF4D4D
            };
            ImDrawList *dl2 = ImGui::GetWindowDrawList();
            uint32_t cur = g_nick_rgb.load();
            for (int i = 0; i < 8; i++) {
                ImVec2 sp = ImGui::GetCursorScreenPos();
                const float sz = 18.0f;
                ImGui::PushID(100 + i);
                ImGui::InvisibleButton("##pal", ImVec2(sz + 6.0f, sz));
                ImGui::PopID();
                bool sel = (cur & 0xFFFFFFu) == (kPal[i] & 0xFFFFFFu);
                uint32_t c = kPal[i];
                dl2->AddRectFilled(ImVec2(sp.x + 1, sp.y + 1), ImVec2(sp.x + 1 + sz, sp.y + 1 + sz),
                                   IM_COL32((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF, 255), 5.0f);
                if (sel)
                    dl2->AddRect(ImVec2(sp.x, sp.y), ImVec2(sp.x + sz + 2, sp.y + sz + 2),
                                 ImGui::GetColorU32(SB_TEXT), 6.0f, 0, 1.6f);
                if (ImGui::IsItemClicked()) {
                    g_nick_rgb.store(c & 0xFFFFFFu);
                    g_nick_dirty.store(true);
                    sb_nick_persist();
                }
                if (i < 7) ImGui::SameLine(0, 4.0f);
            }
            ImGui::NewLine();
            static ImVec4 pick;
            pick = ImVec4(((cur >> 16) & 0xFF) / 255.0f, ((cur >> 8) & 0xFF) / 255.0f, (cur & 0xFF) / 255.0f, 1.0f);
            sb_color("Custom color", "##nick_pick", &pick);
            uint32_t nv = ((uint32_t)(pick.x * 255.0f + 0.5f) << 16) |
                          ((uint32_t)(pick.y * 255.0f + 0.5f) << 8) |
                          (uint32_t)(pick.z * 255.0f + 0.5f);
            if (nv != cur) {
                g_nick_rgb.store(nv);
                g_nick_dirty.store(true);
            }
        }
    }

    int st = g_nick_status.load();
    if (g_font_text) ImGui::PushFont(g_font_text, 10.5f);
    const char *stxt = st == 0 ? "off" : st == 1 ? "waiting for game data..." : st == 2 ? "applied (client-side)" : "apply failed";
    ImGui::TextColored(st == 2 ? SB_MINT : SB_FAINT, "%s", stxt);
    if (g_font_text) ImGui::PopFont();

    sb_group_end();
}

// ---------------------------------------------------------------------------
// Меню celestia.fun: боковая панель (по алфавиту) + контент + анимации
// ---------------------------------------------------------------------------

enum SbTab { TAB_VISUAL = 0, TAB_IDENTITY, TAB_DEBUG, TAB_SKINS, TAB_FILES, TAB_COUNT };
struct SbTabDef { const char *name; int id; };
static const SbTabDef kTabs[TAB_COUNT] = {
    { "Visual",   TAB_VISUAL },
    { "Identity", TAB_IDENTITY },
    { "Debug",    TAB_DEBUG },
    { "Skins",    TAB_SKINS },
    { "Files",    TAB_FILES },
};
static int g_active_tab = 0;
static float g_open_t = 0.0f;
static float g_close_t = 0.0f;
static float g_tab_t = 1.0f;
static int g_tab_prev = 0;
static float g_pill_from = 0.0f;
static float g_pill_slot = 0.0f;
static float g_tab_hover[TAB_COUNT] = {0};
static float g_win_x_saved = 0.0f;
static float g_win_y_saved = 0.0f;
static float g_win_w_saved = 0.0f;
static float g_win_h_saved = 0.0f;
static bool g_win_pos_init = false;

static void sb_draw_intro(void) {
    ImGuiIO &io = ImGui::GetIO();
    float dt = std::min(io.DeltaTime, 0.05f);
    g_intro_t += dt;
    const float total = 3.20f;
    if (g_intro_t >= total) {
        g_intro_state.store(2);
        sb_set_show(true);
        return;
    }

    float t = (float)ImGui::GetTime();
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    ImVec2 center(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f);

    // Phase 1 (0.00-0.55): Star appears & grows
    // Phase 2 (0.55-1.85): Star shifts left, "celestia.fun" slides out from star
    // Phase 3 (1.85-2.55): Text pulls back into the star, star returns to center
    // Phase 4 (2.55-3.20): Star shines/flashes brightly, then fades into menu
    float star_scale = 1.0f;
    float star_alpha = 1.0f;
    float star_x = center.x;
    float star_glow = 0.55f + 0.25f * sinf(t * 4.0f);
    float text_alpha = 0.0f;
    float text_shift = 0.0f; // 0 = at star, 1 = expanded right

    if (g_intro_t < 0.55f) {
        float u = g_intro_t / 0.55f;
        star_scale = 0.15f + 0.85f * sb_ease_out_back(u);
        star_alpha = sb_ease_out_quint(u);
    } else if (g_intro_t < 1.85f) {
        float u = std::min(1.0f, (g_intro_t - 0.55f) / 0.55f);
        float e = sb_ease_out_quint(u);
        star_x = center.x - 74.0f * e;
        text_shift = e;
        text_alpha = e;
    } else if (g_intro_t < 2.55f) {
        float u = (g_intro_t - 1.85f) / 0.70f;
        float e = sb_ease_in_cubic(u);
        star_x = center.x - 74.0f * (1.0f - e);
        text_shift = 1.0f - e;
        text_alpha = 1.0f - e;
        star_glow = 0.65f + 0.55f * e;
    } else {
        float u = (g_intro_t - 2.55f) / 0.65f;
        float peak = sinf(u * 3.14159f);
        star_scale = 1.0f + 0.65f * peak;
        star_glow = 0.9f + 1.1f * peak;
        star_alpha = (u < 0.65f) ? 1.0f : (1.0f - (u - 0.65f) / 0.35f);
        if (peak > 0.05f) {
            float ray = 36.0f * peak;
            ImU32 rcol = IM_COL32(160, 225, 255, (int)(180.0f * peak * star_alpha));
            dl->AddLine(ImVec2(center.x - ray, center.y), ImVec2(center.x + ray, center.y), rcol, 1.8f);
            dl->AddLine(ImVec2(center.x, center.y - ray), ImVec2(center.x, center.y + ray), rcol, 1.8f);
        }
    }

    // Subtle dark backdrop pill behind logo when text is visible
    if (text_alpha > 0.02f) {
        float pw = 230.0f * (0.4f + 0.6f * text_shift), ph = 52.0f;
        ImVec2 p0(center.x - pw * 0.5f, center.y - ph * 0.5f);
        ImVec2 p1(center.x + pw * 0.5f, center.y + ph * 0.5f);
        dl->AddRectFilled(p0, p1, IM_COL32(8, 12, 18, (int)(220.0f * text_alpha)), 10.0f);
        dl->AddRect(p0, p1, IM_COL32(43, 163, 255, (int)(110.0f * text_alpha)), 10.0f, 0, 1.0f);
    }

    // Draw expanding/collapsing brand text clipped right of star
    if (text_alpha > 0.02f) {
        if (g_font_title) ImGui::PushFont(g_font_title, 22.0f);
        ImVec2 csz = ImGui::CalcTextSize("celestia");
        float tx = star_x + 22.0f * text_shift;
        float ty = center.y - csz.y * 0.5f;
        dl->PushClipRect(ImVec2(star_x, center.y - 30.0f), ImVec2(center.x + 160.0f, center.y + 30.0f), true);
        dl->AddText(ImVec2(tx, ty), IM_COL32(240, 244, 250, (int)(255.0f * text_alpha)), "celestia");
        dl->AddText(ImVec2(tx + csz.x + 1.0f, ty), IM_COL32(43, 163, 255, (int)(255.0f * text_alpha)), ".fun");
        dl->PopClipRect();
        if (g_font_title) ImGui::PopFont();
    }

    // Draw main shining star
    ImVec2 sc(star_x, center.y);
    sb_draw_star(dl, sc, 13.0f * star_scale,
                 IM_COL32(102, 194, 255, (int)(255.0f * star_alpha)),
                 star_glow * star_alpha, t * 0.35f);
    if (star_alpha > 0.2f)
        sb_orbit_star(dl, sc, 12.0f * star_scale, t, 2.2f);
}

static void sb_draw_ui(void) {
    ImGuiIO &io = ImGui::GetIO();
    float dt = std::min(io.DeltaTime, 0.05f);
    if (g_anim_restart.exchange(false)) {
        g_open_t = 0.0f;
        g_close_t = 0.0f;
        g_tab_t = 1.0f;
        g_tab_prev = g_active_tab;
        g_pill_from = (float)g_active_tab;
        g_pill_slot = (float)g_active_tab;
    }

    bool closing = g_ui_closing.load();
    float open_e = 1.0f;
    float win_scale = 1.0f;
    if (closing) {
        g_close_t = std::min(1.0f, g_close_t + dt / 0.20f);
        float ce = sb_ease_in_cubic(g_close_t);
        open_e = 1.0f - ce;
        win_scale = 1.0f - 0.06f * ce;
        if (g_close_t >= 1.0f) {
            g_close_t = 0.0f;
            g_show.store(false);
            g_ui_closing.store(false);
            return;
        }
    } else {
        g_open_t = std::min(1.0f, g_open_t + dt / 0.30f);
        open_e = sb_ease_out_quint(g_open_t);
        win_scale = 0.94f + 0.06f * open_e;
    }

    if (g_tab_prev != g_active_tab) {
        g_pill_from = g_pill_slot;
        g_tab_prev = g_active_tab;
        g_tab_t = 0.0f;
    }
    g_tab_t = std::min(1.0f, g_tab_t + dt / 0.32f);
    float tab_e = sb_ease_out_quint(std::min(1.0f, g_tab_t / 0.8125f));
    g_pill_slot = g_pill_from + ((float)g_active_tab - g_pill_from) * sb_ease_out_back(g_tab_t);
    float t = (float)ImGui::GetTime();

    if (!g_win_pos_init) {
        float W = std::min(480.0f, io.DisplaySize.x - 16.0f);
        float H = std::min(342.0f, io.DisplaySize.y - 14.0f);
        if (W < 340.0f) W = io.DisplaySize.x;
        if (H < 210.0f) H = io.DisplaySize.y;
        g_win_w_saved = W;
        g_win_h_saved = H;
        g_win_x_saved = (io.DisplaySize.x - W) * 0.5f;
        g_win_y_saved = (io.DisplaySize.y - H) * 0.5f;
        g_win_pos_init = true;
    }

    bool animating_win = (g_open_t < 1.0f || closing);
    float Ws = g_win_w_saved * win_scale;
    float Hs = g_win_h_saved * win_scale;
    float cx = g_win_x_saved + g_win_w_saved * 0.5f;
    float cy = g_win_y_saved + g_win_h_saved * 0.5f;

    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, std::max(0.01f, open_e));
    ImGui::SetNextWindowSizeConstraints(ImVec2(320.0f, 190.0f), ImVec2(io.DisplaySize.x, io.DisplaySize.y));
    if (animating_win) {
        ImGui::SetNextWindowPos(ImVec2(cx - Ws * 0.5f, cy - Hs * 0.5f), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(Ws, Hs), ImGuiCond_Always);
    } else {
        ImGui::SetNextWindowPos(ImVec2(g_win_x_saved, g_win_y_saved), ImGuiCond_Once);
        ImGui::SetNextWindowSize(ImVec2(g_win_w_saved, g_win_h_saved), ImGuiCond_Once);
    }
    ImGui::Begin("celestia.fun##sb_main", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);

    ImVec2 wp = ImGui::GetWindowPos();
    ImVec2 ws = ImGui::GetWindowSize();
    if (!animating_win) {
        g_win_x_saved = wp.x;
        g_win_y_saved = wp.y;
        g_win_w_saved = ws.x;
        g_win_h_saved = ws.y;
    }
    ImDrawList *wdl = ImGui::GetWindowDrawList();

    // Subtle Neverlose top-right ambient glow clipped to window
    wdl->PushClipRect(wp, ImVec2(wp.x + ws.x, wp.y + ws.y));
    wdl->AddCircleFilled(ImVec2(wp.x + ws.x * 0.88f, wp.y), ws.x * 0.42f,
                         IM_COL32(43, 163, 255, (int)(16.0f * open_e)), 28);
    wdl->PopClipRect();

    const float side_w = 122.0f;

    // --- Neverlose Left Sidebar ---
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.020f, 0.031f, 0.051f, 0.98f)); // #05080D
    ImGui::BeginChild("##sb_side", ImVec2(side_w, ws.y), ImGuiChildFlags_None);
    ImGui::PopStyleColor();
    ImDrawList *sdl = ImGui::GetWindowDrawList();
    // Right divider line of sidebar
    sdl->AddLine(ImVec2(wp.x + side_w - 1.0f, wp.y), ImVec2(wp.x + side_w - 1.0f, wp.y + ws.y),
                 IM_COL32(27, 38, 56, 255), 1.0f);

    // Brand header in sidebar
    ImGui::Dummy(ImVec2(0, 10));
    ImVec2 bpos = ImGui::GetCursorScreenPos();
    ImVec2 star_c(bpos.x + 17.0f, bpos.y + 9.0f);
    sb_draw_star(sdl, star_c, 7.5f, ImGui::GetColorU32(SB_CYAN2), (0.45f + 0.35f * sinf(t * 2.2f)) * open_e, t * 0.25f);
    sb_orbit_star(sdl, star_c, 7.0f, t, 1.5f);
    ImGui::SetCursorPosX(30);
    if (g_font_title) ImGui::PushFont(g_font_title, 15.5f);
    ImGui::TextColored(SB_TEXT, "celestia");
    ImGui::SameLine(0, 1);
    ImGui::TextColored(SB_CYAN, ".fun");
    if (g_font_title) ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, 6));
    sdl->AddLine(ImVec2(wp.x + 10.0f, ImGui::GetCursorScreenPos().y),
                 ImVec2(wp.x + side_w - 10.0f, ImGui::GetCursorScreenPos().y), IM_COL32(27, 38, 56, 255), 1.0f);
    ImGui::Dummy(ImVec2(0, 6));

    // Category tabs
    const float slot_h = 26.0f, slot_gap = 3.0f;
    ImVec2 tabs_base = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(side_w, TAB_COUNT * slot_h + (TAB_COUNT - 1) * slot_gap));

    float pill_y = tabs_base.y + g_pill_slot * (slot_h + slot_gap);
    float px0 = tabs_base.x + 8.0f, px1 = tabs_base.x + side_w - 8.0f;
    sdl->AddRectFilled(ImVec2(px0, pill_y), ImVec2(px1, pill_y + slot_h),
                       IM_COL32(43, 163, 255, (int)(38.0f * open_e)), 5.0f);
    sdl->AddRectFilled(ImVec2(px0, pill_y + 5.0f), ImVec2(px0 + 3.0f, pill_y + slot_h - 5.0f),
                       IM_COL32(43, 163, 255, (int)(255.0f * open_e)), 1.5f);

    for (int i = 0; i < TAB_COUNT; i++) {
        ImVec2 rmin(tabs_base.x + 8.0f, tabs_base.y + i * (slot_h + slot_gap));
        ImGui::SetCursorScreenPos(rmin);
        ImGui::PushID(i);
        ImGui::InvisibleButton("##sb_tab", ImVec2(side_w - 16.0f, slot_h));
        bool hov = ImGui::IsItemHovered();
        if (ImGui::IsItemClicked()) g_active_tab = i;
        ImGui::PopID();
        float target_h = (g_active_tab == i) ? 1.0f : (hov ? 0.55f : 0.0f);
        g_tab_hover[i] += (target_h - g_tab_hover[i]) * std::min(1.0f, dt * 16.0f);
        float k = (g_active_tab == i) ? 1.0f : g_tab_hover[i];
        ImVec4 base_c = (g_active_tab == i) ? SB_TEXT : SB_CYAN2;
        ImVec4 c(SB_DIM.x + (base_c.x - SB_DIM.x) * k, SB_DIM.y + (base_c.y - SB_DIM.y) * k,
                 SB_DIM.z + (base_c.z - SB_DIM.z) * k, open_e);
        ImVec2 tsz = ImGui::CalcTextSize(kTabs[i].name);
        sdl->AddText(ImVec2(rmin.x + 12.0f, rmin.y + (slot_h - tsz.y) * 0.5f), ImGui::GetColorU32(c), kTabs[i].name);
    }

    // --- User Profile Card at bottom of sidebar ---
    {
        float card_h = 44.0f;
        float cy0 = wp.y + ws.y - card_h - 6.0f;
        ImVec2 cp0(wp.x + 7.0f, cy0), cp1(wp.x + side_w - 8.0f, cy0 + card_h);
        sdl->AddLine(ImVec2(wp.x + 10.0f, cy0 - 5.0f), ImVec2(wp.x + side_w - 10.0f, cy0 - 5.0f),
                     IM_COL32(27, 38, 56, 255), 1.0f);
        sdl->AddRectFilled(cp0, cp1, IM_COL32(14, 20, 31, (int)(225.0f * open_e)), 6.0f);
        sdl->AddRect(cp0, cp1, IM_COL32(27, 38, 56, (int)(255.0f * open_e)), 6.0f, 0, 1.0f);
        float av_sz = 28.0f;
        ImVec2 av0(cp0.x + 7.0f, cp0.y + (card_h - av_sz) * 0.5f);
        ImVec2 av1(av0.x + av_sz, av0.y + av_sz);
        if (g_avatar_tex) {
            sdl->AddImageRounded((ImTextureID)(uintptr_t)(__bridge void *)g_avatar_tex,
                                 av0, av1, ImVec2(0, 0), ImVec2(1, 1),
                                 IM_COL32(255, 255, 255, (int)(255.0f * open_e)), 6.0f);
        } else {
            sdl->AddRectFilled(av0, av1, IM_COL32(43, 163, 255, 120), 6.0f);
        }
        sdl->AddRect(av0, av1, IM_COL32(43, 163, 255, (int)(180.0f * open_e)), 6.0f, 0, 1.0f);
        // Online mint dot
        sdl->AddCircleFilled(ImVec2(av1.x - 2.0f, av1.y - 2.0f), 3.5f, IM_COL32(5, 8, 13, 255), 10);
        sdl->AddCircleFilled(ImVec2(av1.x - 2.0f, av1.y - 2.0f), 2.3f, ImGui::GetColorU32(SB_MINT), 10);

        float tx = av1.x + 7.0f;
        if (g_font_text) ImGui::PushFont(g_font_text, 12.0f);
        sdl->AddText(ImVec2(tx, cp0.y + 7.0f), IM_COL32(240, 244, 250, (int)(255.0f * open_e)), "cursed");
        if (g_font_text) ImGui::PopFont();
        if (g_font_text) ImGui::PushFont(g_font_text, 10.0f);
        sdl->AddText(ImVec2(tx, cp0.y + 22.0f), IM_COL32(43, 163, 255, (int)(230.0f * open_e)), SB_VERSION);
        if (g_font_text) ImGui::PopFont();
    }
    ImGui::EndChild();

    ImGui::SameLine(0, 0);

    // --- Right Main Area (Header + Content) ---
    ImGui::BeginChild("##sb_main_area", ImVec2(0, ws.y), ImGuiChildFlags_None);
    float body_w = ImGui::GetContentRegionAvail().x;

    // Top Header Bar (34pt) — draggable
    ImGui::Dummy(ImVec2(0, 6));
    ImGui::SetCursorPosX(12);
    if (g_font_title) ImGui::PushFont(g_font_title, 15.5f);
    ImGui::TextColored(SB_TEXT, "%s", kTabs[g_active_tab].name);
    if (g_font_title) ImGui::PopFont();

    ImGui::SameLine(std::max(body_w - 155.0f, 110.0f));
    bool drone_on = g_drone.load();
    ImGui::TextColored(SB_FAINT, "pid %d", getpid());
    ImGui::SameLine(0, 8);
    ImGui::TextColored(drone_on ? SB_MINT : SB_FAINT, drone_on ? "drone" : "idle");
    ImGui::SameLine(0, 10);
    if (ImGui::SmallButton("Hide##sb_hide")) {
        g_ui_closing.store(true);
        g_dismiss_gesture.store(true);
        sb_logf("menu CLOSE (button)");
    }

    ImGui::Dummy(ImVec2(0, 2));
    {
        ImVec2 sp = ImGui::GetCursorScreenPos();
        sb_shimmer(ImGui::GetWindowDrawList(), wp.x + side_w, wp.x + ws.x, sp.y, t);
        ImGui::Dummy(ImVec2(0, 4));
    }

    // Content area
    ImGui::BeginChild("##sb_body", ImVec2(0, 0), ImGuiChildFlags_None);
    float ind = 10.0f + (1.0f - tab_e) * 10.0f;
    ImGui::Indent(ind);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, open_e * (0.25f + 0.75f * tab_e));
    switch (kTabs[g_active_tab].id) {
        case TAB_VISUAL:   sb_page_visual();   break;
        case TAB_IDENTITY: sb_page_identity(); break;
        case TAB_DEBUG:    sb_page_debug();    break;
        case TAB_SKINS:    sb_page_skins();    break;
        case TAB_FILES:    sb_page_files();    break;
    }
    ImGui::PopStyleVar();
    ImGui::Unindent(ind);
    ImGui::EndChild();
    ImGui::EndChild();

    ImGui::End();
    ImGui::PopStyleVar();

    // Subtle Neverlose cyan edge bloom
    if (open_e > 0.05f) {
        ImDrawList *fdl = ImGui::GetForegroundDrawList();
        const int alphas[3] = { 16, 9, 4 };
        for (int i = 0; i < 3; i++) {
            float d = (float)(i + 1) * 2.0f;
            fdl->AddRect(ImVec2(wp.x - d, wp.y - d), ImVec2(wp.x + ws.x + d, wp.y + ws.y + d),
                         IM_COL32(43, 163, 255, (int)(alphas[i] * open_e)), 8.0f + d, 0, 1.5f);
        }
    }
}

// ---------------------------------------------------------------------------
// Перехват Metal presentDrawable:
// ---------------------------------------------------------------------------

static void sb_maybe_render(id cb, id drawable) {
    static bool logged_frame = false;
    if (!cb || !drawable) { logged_frame = false; return; }
    id<MTLCommandBuffer> cmd = (id<MTLCommandBuffer>)cb;
    if (cmd.status != MTLCommandBufferStatusNotEnqueued) return;

    if (g_intro_state.load() == 0 && g_init_time > 0.0 && (CFAbsoluteTimeGetCurrent() - g_init_time) >= SB_INTRO_DELAY_S) {
        int exp0 = 0;
        if (g_intro_state.compare_exchange_strong(exp0, 1))
            sb_logf("intro: firing at %.1fs after init (delay=%.1fs)", CFAbsoluteTimeGetCurrent() - g_init_time, (double)SB_INTRO_DELAY_S);
    }
    bool show = g_show.load();
    bool closing = g_ui_closing.load();
    int intro = g_intro_state.load();
    bool esp_on = g_esp.load();
    // Меню закрыто: рендерим Metal-оверлей (ESP) только если бой стабилен.
    // Во время перехода лобби->матч g_esp_overlay_ok=false -> пропускаем пасс (фикс краша Metal/MTLReportFailure).
    if (!show && !closing && intro != 1 && (!esp_on || !g_esp_overlay_ok.load())) { logged_frame = false; return; }

    id<MTLDevice> cmd_dev = cmd.device;
    static std::once_flag once;
    std::call_once(once, [cmd_dev]() { sb_init_imgui(cmd_dev); });
    if (!g_imgui_ok.load()) return;
    std::lock_guard<std::mutex> lk(g_render_mu);
    @autoreleasepool {
        id<MTLTexture> tex = nil;
        @try { tex = [(id<CAMetalDrawable>)drawable texture]; } @catch (NSException *e) { tex = nil; }
        if (!tex || tex.width < 64 || tex.height < 64) return;
        float vw = g_view_w.load(), vh = g_view_h.load();
        if (vw < 32.0f || vh < 32.0f) {
            float sc = g_scale.load();
            if (sc <= 0.0f) sc = 1.0f;
            vw = (float)tex.width / sc; vh = (float)tex.height / sc;
        }
        ImGuiIO &io = ImGui::GetIO();
        io.DisplaySize = ImVec2(vw, vh);
        io.DisplayFramebufferScale = ImVec2((float)tex.width / vw, (float)tex.height / vh);
        g_disp_w.store(vw); g_disp_h.store(vh);
        g_tex_w.store((int)tex.width); g_tex_h.store((int)tex.height);
        sb_pump_events();
        show = g_show.load();
        closing = g_ui_closing.load();
        intro = g_intro_state.load();
        if (!show && !closing && intro != 1 && !g_esp.load()) return;
        if (!logged_frame) {
            logged_frame = true;
            sb_logf("render: disp=%.1fx%.1f fb=%.2fx%.2f tex=%ux%u", vw, vh,
                    io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y,
                    (unsigned)tex.width, (unsigned)tex.height);
        }

        MTLRenderPassDescriptor *rpd = [MTLRenderPassDescriptor renderPassDescriptor];
        rpd.colorAttachments[0].texture = tex;
        rpd.colorAttachments[0].loadAction = MTLLoadActionLoad;
        rpd.colorAttachments[0].storeAction = MTLStoreActionStore;

        @try { ImGui_ImplMetal_NewFrame(rpd); } @catch (NSException *e) { return; }
        ImGui::NewFrame();
        if (intro == 1) sb_draw_intro();
        if (show || closing) sb_draw_ui();
        sb_esp_draw();
        ImGui::Render();

        id<MTLRenderCommandEncoder> enc = nil;
        @try { enc = [cmd renderCommandEncoderWithDescriptor:rpd]; } @catch (NSException *e) { enc = nil; }
        if (enc) {
            @try { ImGui_ImplMetal_RenderDrawData(ImGui::GetDrawData(), cmd, enc); } @catch (NSException *e) {}
            [enc endEncoding];
        }
    }
}

static void sb_present(id self, SEL _cmd, id drawable) {
    IMP orig = sb_orig_for(self, _cmd);
    sb_maybe_render(self, drawable);
    if (orig) ((void(*)(id, SEL, id))orig)(self, _cmd, drawable);
}

static void sb_present_dur(id self, SEL _cmd, id drawable, double dur) {
    IMP orig = sb_orig_for(self, _cmd);
    sb_maybe_render(self, drawable);
    if (orig) ((void(*)(id, SEL, id, double))orig)(self, _cmd, drawable, dur);
}

static void sb_present_time(id self, SEL _cmd, id drawable, double when) {
    IMP orig = sb_orig_for(self, _cmd);
    sb_maybe_render(self, drawable);
    if (orig) ((void(*)(id, SEL, id, double))orig)(self, _cmd, drawable, when);
}

static void sb_install_present_hooks(void);

static id sb_next_drawable(id self, SEL _cmd) {
    IMP orig = sb_orig_for(self, _cmd);
    id d = orig ? ((id(*)(id, SEL))orig)(self, _cmd) : nil;
    sb_install_present_hooks();
    return d;
}

static std::atomic<bool> g_present_hooked(false);
static std::mutex g_hook_mu;

static void sb_install_present_hooks(void) {
    if (g_present_hooked.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lk(g_hook_mu);
    if (g_present_hooked.load(std::memory_order_relaxed)) return;
    static const char *names[3] = {
        "presentDrawable:",
        "presentDrawable:afterMinimumDuration:",
        "presentDrawable:atTime:"
    };
    IMP imps[3] = { (IMP)sb_present, (IMP)sb_present_dur, (IMP)sb_present_time };
    int cls_count = objc_getClassList(NULL, 0);
    if (cls_count <= 0) return;
    std::vector<__unsafe_unretained Class> classes(cls_count);
    cls_count = objc_getClassList(classes.data(), cls_count);
    int added = 0;
    for (int s = 0; s < 3; s++) {
        SEL sel = sel_registerName(names[s]);
        for (int i = 0; i < cls_count; i++) {
            Class cls = classes[i];
            unsigned int cnt = 0;
            Method *list = class_copyMethodList(cls, &cnt);
            if (!list) continue;
            for (unsigned j = 0; j < cnt; j++) {
                if (!sel_isEqual(method_getName(list[j]), sel)) continue;
                Method m = list[j];
                if (method_getImplementation(m) == imps[s]) continue;
                IMP old = method_setImplementation(m, imps[s]);
                sb_record_swz(m, old);
                added++;
            }
            free(list);
        }
    }
    if (added > 0) g_present_hooked.store(true, std::memory_order_release);
    sb_logf("present hooks: added=%d classes=%d", added, cls_count);
}

// ---------------------------------------------------------------------------
// Crash-логгер: ловим SIGSEGV/SIGBUS/... и пишем стек в тот же .cache_state,
// чтобы точное место падения ESP/модов было видно в логе (best-effort,
// async-signal-safe насколько возможно; после лога роняем процесс как обычно).
// ---------------------------------------------------------------------------

static int g_crash_log_fd = -1;
static char g_crash_log_path[512] = {0};

static void sb_crash_handler(int sig, siginfo_t *info, void *uctx) {
    (void)uctx;
    int fd = g_crash_log_fd;
    if (fd < 0 && g_crash_log_path[0]) {
        fd = open(g_crash_log_path, O_WRONLY | O_APPEND | O_CREAT, 0644);
        g_crash_log_fd = fd;
    }
    if (fd < 0) { signal(sig, SIG_DFL); return; }
    char buf[320];
    int n = snprintf(buf, sizeof(buf),
        "\n=== CELESTIA CRASH sig=%d code=%d addr=%p esp=%d show=%d ===\n",
        sig, info ? info->si_code : 0, info ? info->si_addr : nullptr,
        g_esp.load() ? 1 : 0, g_show.load() ? 1 : 0);
    if (n > 0) { ssize_t w = write(fd, buf, (size_t)n); (void)w; }
    void *bt[48];
    int frames = backtrace(bt, 48);
    if (frames > 0) backtrace_symbols_fd(bt, frames, fd);
    // сырые адреса (для ручного резолва по UnityFramework/methods_rva.tsv)
    char hx[48 * 20];
    int hn = 0;
    for (int i = 0; i < frames && hn < (int)sizeof(hx) - 24; i++)
        hn += snprintf(hx + hn, sizeof(hx) - (size_t)hn, "%p ", bt[i]);
    if (hn > 0) {
        char pre[8] = "BT: ";
        write(fd, pre, 4);
        write(fd, hx, (size_t)hn);
        write(fd, "\n", 1);
    }
    write(fd, "=== END CRASH ===\n", 17);
    signal(sig, SIG_DFL);  // процесс упадёт штатно (iOS снимет свой crash report)
}

static void sb_install_crash_logger(void) {
    @autoreleasepool {
        NSString *p = sb_log_path();
        if (p.length) {
            const char *u = [p UTF8String];
            if (u) { strncpy(g_crash_log_path, u, sizeof(g_crash_log_path) - 1); g_crash_log_path[sizeof(g_crash_log_path) - 1] = 0; }
        }
    }
    if (g_crash_log_path[0])
        g_crash_log_fd = open(g_crash_log_path, O_WRONLY | O_APPEND | O_CREAT, 0644);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = sb_crash_handler;
    sa.sa_flags = SA_SIGINFO;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGSEGV, &sa, nullptr);
    sigaction(SIGBUS,  &sa, nullptr);
    sigaction(SIGILL,  &sa, nullptr);
    sigaction(SIGABRT, &sa, nullptr);
    sigaction(SIGFPE,  &sa, nullptr);
}

// ---------------------------------------------------------------------------
// Точка входа
// ---------------------------------------------------------------------------

__attribute__((constructor))
static void celestia_init(void) {
    @autoreleasepool {
        g_init_time = CFAbsoluteTimeGetCurrent();
        g_home = [NSHomeDirectory() UTF8String];
        sb_find_ip();
        sb_nick_load();
        sb_logf("=== celestia.fun dylib LOADED %s pid=%d uid=%d ===", SB_VERSION, getpid(), getuid());
        g_scale.store((float)[UIScreen mainScreen].scale);
        sb_find_uf_base();
        sb_logf("UnityFramework base: %p", g_uf_base);
        sb_install_crash_logger();
        sb_start_debug_server();

        Class appCls = objc_getClass("UIApplication");
        if (appCls) {
            Method m = class_getInstanceMethod(appCls, @selector(sendEvent:));
            if (m) {
                g_orig_send_event = method_setImplementation(m, (IMP)sb_send_event);
                sb_logf("sendEvent hook: %s", g_orig_send_event ? "ok" : "fail");
            }
        }

        Class layerCls = objc_getClass("CAMetalLayer");
        if (layerCls) {
            Method m = class_getInstanceMethod(layerCls, @selector(nextDrawable));
            if (m) {
                IMP old = method_setImplementation(m, (IMP)sb_next_drawable);
                sb_record_swz(m, old);
                sb_logf("nextDrawable hook: ok");
            }
        }

        sb_install_present_hooks();
        sb_start_ticker();
    }
}
