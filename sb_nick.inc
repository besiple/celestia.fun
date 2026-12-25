// Identity: client-side custom nickname / color / hide own name.
// Пишет системное поле SystemData.m_strRoleName (static string в static_fields).
//   getter  GetRealName              @0x5304a70 (return static_fields+0x980)
//   setter  set_m_strRoleName        @0x5304aa8 (str x0, [static_fields+0x980] + write barrier)
//   string  il2cpp_string_new        @0x3ede674 (exported)
// Меняет только то, что видим локально (лобби/меню/боевой HUD); на сервер и другим
// игрокам не уходит. Поддерживает rich-text <color=#RRGGBB> (рендерит TextMeshPro).
#include <fstream>
#include <mach/mach.h>
#include <sys/mman.h>
#include <libkern/OSCacheControl.h>

static std::atomic<bool>     g_nick_on(false);
static std::atomic<bool>     g_nick_hide(false);
static std::atomic<bool>     g_nick_color_on(true);
static std::atomic<bool>     g_nick_rainbow(false);
static std::atomic<uint32_t> g_nick_rgb(0xFF6B9E); // 0xRRGGBB
static std::mutex            g_nick_mu;
static std::string           g_nick_text = "celestia";
static std::atomic<bool>     g_nick_dirty(true);
static std::atomic<int>      g_nick_status(0); // 0=off, 1=waiting il2cpp, 2=applied, 3=failed

static std::atomic<bool>     g_nick_orig_valid(false);
static std::string           g_nick_orig_utf8;
static std::string           g_nick_orig_mu; // guarded copy for UI display

#define SB_NICK_RVA_GET_REAL  0x5304a70ull
#define SB_NICK_RVA_SET_NAME  0x5304aa8ull
#define SB_NICK_RVA_STR_NEW   0x3ede674ull
#define SB_NICK_CFG_REL       "/Library/Caches/.celestia_nick"
#define SB_NICK_MAX_LEN       16

static void sb_logf(const char *fmt, ...);

// --- config persistence -----------------------------------------------------
static void sb_nick_save_locked(void) {
    std::string path = g_home + SB_NICK_CFG_REL;
    std::ofstream f(path.c_str(), std::ios::trunc);
    if (!f) return;
    f << "on=" << (g_nick_on.load() ? 1 : 0) << "\n";
    f << "hide=" << (g_nick_hide.load() ? 1 : 0) << "\n";
    f << "color_on=" << (g_nick_color_on.load() ? 1 : 0) << "\n";
    f << "rainbow=" << (g_nick_rainbow.load() ? 1 : 0) << "\n";
    char hex[16];
    snprintf(hex, sizeof(hex), "%06X", g_nick_rgb.load() & 0xFFFFFFu);
    f << "rgb=" << hex << "\n";
    f << "name=" << g_nick_text << "\n";
    f << "orig=" << g_nick_orig_utf8 << "\n";
}

static void sb_nick_load(void) {
    std::lock_guard<std::mutex> lk(g_nick_mu);
    std::ifstream f((g_home + SB_NICK_CFG_REL).c_str());
    if (!f) return;
    std::string line;
    while (std::getline(f, line)) {
        if (line.rfind("on=", 0) == 0) g_nick_on.store(line[3] == '1');
        else if (line.rfind("hide=", 0) == 0) g_nick_hide.store(line[5] == '1');
        else if (line.rfind("color_on=", 0) == 0) g_nick_color_on.store(line[9] == '1');
        else if (line.rfind("rainbow=", 0) == 0) g_nick_rainbow.store(line[8] == '1');
        else if (line.rfind("rgb=", 0) == 0) {
            unsigned v = 0; sscanf(line.c_str() + 4, "%x", &v);
            g_nick_rgb.store(v & 0xFFFFFFu);
        } else if (line.rfind("name=", 0) == 0) {
            std::string n = line.substr(5);
            if (!n.empty()) g_nick_text = n;
        } else if (line.rfind("orig=", 0) == 0) {
            std::string o = line.substr(5);
            if (!o.empty()) { g_nick_orig_utf8 = o; g_nick_orig_mu = o; g_nick_orig_valid.store(true); }
        }
    }
    g_nick_dirty.store(true);
    sb_logf("nick: cfg loaded on=%d hide=%d color=%d rainbow=%d rgb=%06X name='%s'",
            g_nick_on.load() ? 1 : 0, g_nick_hide.load() ? 1 : 0, g_nick_color_on.load() ? 1 : 0,
            g_nick_rainbow.load() ? 1 : 0, g_nick_rgb.load(), g_nick_text.c_str());
}

// --- string helpers ---------------------------------------------------------
static void sb_nick_hsv(uint32_t *rgb_out, float h) {
    // h in [0,360)
    float s = 0.85f, v = 1.0f;
    float c = v * s, x = c * (1.0f - fabsf(fmodf(h / 60.0f, 2.0f) - 1.0f)), m = v - c;
    float r = 0, g = 0, b = 0;
    if (h < 60) { r = c; g = x; }
    else if (h < 120) { r = x; g = c; }
    else if (h < 180) { g = c; b = x; }
    else if (h < 240) { g = x; b = c; }
    else if (h < 300) { r = x; b = c; }
    else { r = c; b = x; }
    uint32_t R = (uint32_t)((r + m) * 255.0f + 0.5f) & 0xFF;
    uint32_t G = (uint32_t)((g + m) * 255.0f + 0.5f) & 0xFF;
    uint32_t B = (uint32_t)((b + m) * 255.0f + 0.5f) & 0xFF;
    *rgb_out = (R << 16) | (G << 8) | B;
}

static std::string sb_nick_build_locked(void) {
    if (g_nick_hide.load()) return "\xe2\x80\x8b"; // zero-width space = невидимо
    if (g_nick_text.empty()) return "\xe2\x80\x8b";
    // ВАЖНО: rich-text <color=#...> в лейблах ника НЕ парсится (MLBB рендерит теги
    // буквально и TMP auto-size сжимает текст в мелкий). Поэтому только чистый ник.
    return g_nick_text;
}

static std::string sb_il2str_utf8(void *s) {
    if (!s) return "";
    int32_t len = *(int32_t *)((char *)s + 16);
    if (len <= 0 || len > 4096) return "";
    uint16_t *ch = (uint16_t *)((char *)s + 20);
    std::string out;
    out.reserve((size_t)len);
    for (int32_t i = 0; i < len; i++) {
        uint32_t c = ch[i];
        if (c >= 0xD800 && c <= 0xDBFF && i + 1 < len) {
            uint32_t lo = ch[i + 1];
            if (lo >= 0xDC00 && lo <= 0xDFFF) {
                c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00);
                i++;
            }
        }
        if (c < 0x80) out.push_back((char)c);
        else if (c < 0x800) {
            out.push_back((char)(0xC0 | (c >> 6)));
            out.push_back((char)(0x80 | (c & 0x3F)));
        } else if (c < 0x10000) {
            out.push_back((char)(0xE0 | (c >> 12)));
            out.push_back((char)(0x80 | ((c >> 6) & 0x3F)));
            out.push_back((char)(0x80 | (c & 0x3F)));
        } else {
            out.push_back((char)(0xF0 | (c >> 18)));
            out.push_back((char)(0x80 | ((c >> 12) & 0x3F)));
            out.push_back((char)(0x80 | ((c >> 6) & 0x3F)));
            out.push_back((char)(0x80 | (c & 0x3F)));
        }
    }
    return out;
}

// --- runtime code patch ------------------------------------------------------
// Игра пишет реальный ник в SystemData.m_strRoleName (static_fields+0x980) из двух
// мест напрямую (инлайн-стор, не через сеттер):
//   on_Role_Init_SC      @0x12ea5d0 : str x20, [x8, #0x980]
//   on_Role_SetName_SC   @0x12fb124 : str x20, [x8, #0x980]
// Это происходит после нашего тика (логин) -> лобби/профиль успевают закешировать
// оригинал. Патчим оба стора: заменяем на b <stub> (в нулевом кармане __text).
// Stub: сохраняет реальный указатель в g_nick_real_ptr, а в поле пишет наш
// g_nick_override_ptr (если он задан), иначе пробрасывает x20 как было.
static std::atomic<void *> g_nick_override_ptr{nullptr};
static std::atomic<void *> g_nick_real_ptr{nullptr};
static void *g_nick_last_real_ptr = nullptr;
static bool g_nick_patch_tried = false;
static bool g_nick_patch_ok = false;

static int sb_mem_write_rx(uint64_t rva, const void *src, size_t len) {
    uintptr_t addr = (uintptr_t)g_uf_base + (uintptr_t)rva;
    long ps = sysconf(_SC_PAGESIZE);
    if (ps <= 0) ps = 0x4000;
    uintptr_t start = addr & ~((uintptr_t)ps - 1);
    size_t span = (size_t)((addr + len) - start);
    kern_return_t kr = vm_protect(mach_task_self(), (vm_address_t)start, span, FALSE,
                                  VM_PROT_READ | VM_PROT_WRITE | VM_PROT_COPY);
    int mr = 0;
    if (kr != KERN_SUCCESS) {
        mr = mprotect((void *)start, span, PROT_READ | PROT_WRITE | PROT_EXEC);
        if (mr != 0) {
            sb_logf("nick: patch mem failed rva=%llx kr=%d errno=%d", (unsigned long long)rva, (int)kr, errno);
            return -1;
        }
    }
    memcpy((void *)addr, src, len);
    sys_icache_invalidate((void *)addr, len);
    vm_protect(mach_task_self(), (vm_address_t)start, span, FALSE, VM_PROT_READ | VM_PROT_EXECUTE);
    return 0;
}

static int sb_nick_emit_stub(uint64_t cave, uint64_t site, uint64_t back, uint64_t real_addr, uint64_t over_addr) {
    struct __attribute__((packed)) Stub {
        uint32_t w[9];
        uint32_t pad;
        uint64_t real;
        uint64_t over;
    } st;
    memset(&st, 0, sizeof(st));
    st.w[0] = 0x58000149u; // ldr x9, [pc, #0x28]   (&g_nick_real_ptr)
    st.w[1] = 0xF9000134u; // str x20, [x9]         (save real Il2CppString*)
    st.w[2] = 0x58000149u; // ldr x9, [pc, #0x28]   (&g_nick_override_ptr)
    st.w[3] = 0xF9400129u; // ldr x9, [x9]
    st.w[4] = 0xB4000049u; // cbz x9, +8 (mov x9,x20)
    st.w[5] = 0x14000002u; // b +8 (str x9,[x8,#0x980])
    st.w[6] = 0xAA1403E9u; // mov x9, x20
    st.w[7] = 0xF904C109u; // str x9, [x8, #0x980]
    int64_t d = (int64_t)back - (int64_t)(cave + 0x20);
    st.w[8] = 0x14000000u | ((uint32_t)((d >> 2)) & 0x03FFFFFFu); // b back
    st.real = real_addr;
    st.over = over_addr;
    int rc = sb_mem_write_rx(cave, &st, sizeof(st));
    if (rc != 0) return rc;
    int64_t ds = (int64_t)cave - (int64_t)site;
    uint32_t bw = 0x14000000u | ((uint32_t)((ds >> 2)) & 0x03FFFFFFu); // b cave
    return sb_mem_write_rx(site, &bw, sizeof(bw));
}

static void sb_nick_install_patch(void) {
    if (g_nick_patch_tried) return;
    g_nick_patch_tried = true;
    if (!g_uf_base) return;
    // небольшие клетки-пустыри в __text (нули в файле)
    const uint64_t C1 = 0xcd3140ull, C2 = 0xcd3180ull;
    const uint64_t S1 = 0x12ea5d0ull, S2 = 0x12fb124ull;
    uint64_t ra = (uint64_t)(uintptr_t)&g_nick_real_ptr;
    uint64_t oa = (uint64_t)(uintptr_t)&g_nick_override_ptr;
    int r1 = sb_nick_emit_stub(C1, S1, S1 + 4, ra, oa);
    int r2 = (r1 == 0) ? sb_nick_emit_stub(C2, S2, S2 + 4, ra, oa) : -99;
    g_nick_patch_ok = (r1 == 0 && r2 == 0);
    sb_logf("nick: store-redirect patch %s (r1=%d r2=%d)", g_nick_patch_ok ? "OK" : "FAILED", r1, r2);
}

// --- il2cpp apply tick (main queue, 30Hz) -----------------------------------
static void *g_nick_applied_ptr = nullptr;
static std::string g_nick_applied_str;
static double g_nick_last_log = 0.0;

static void sb_nick_tick(void) {
    if (!g_uf_base) return;
    bool on = g_nick_on.load();
    if (!on && g_nick_applied_ptr == nullptr) {
        if (g_nick_status.load() != 0) g_nick_status.store(0);
        return;
    }
    if (on && !g_nick_patch_tried) sb_nick_install_patch();

    if (!sb_il2_load() || !g_il2.domain_get) { g_nick_status.store(1); return; }
    if (!g_il2.domain_get()) { g_nick_status.store(1); return; }

    void (*setter)(void *) = (void (*)(void *))((char *)g_uf_base + SB_NICK_RVA_SET_NAME);
    void *(*str_new)(const char *) = (void *(*)(const char *))((char *)g_uf_base + SB_NICK_RVA_STR_NEW);

    // SystemData klass -> static_fields (как в сгенерированном геттере)
    void *klass = *(void **)((char *)g_uf_base + 0x8eb2950ull);
    void *sf = klass ? *(void **)((char *)klass + 0xa8) : nullptr;

    if (!on) {
        g_nick_override_ptr.store(nullptr);
        if (g_nick_applied_ptr && sf) {
            void *real = g_nick_real_ptr.load();
            if (real) {
                setter(real);
            } else {
                std::string orig;
                { std::lock_guard<std::mutex> lk(g_nick_mu); orig = g_nick_orig_utf8; }
                if (!orig.empty()) setter(str_new(orig.c_str()));
            }
            sb_logf("nick: disabled, restored original");
        }
        g_nick_applied_ptr = nullptr;
        g_nick_applied_str.clear();
        g_nick_status.store(0);
        return;
    }

    if (!sf) { g_nick_status.store(1); return; }

    // Ловим реальный ник: либо из stub (последний указатель, что игра пыталась записать),
    // либо из текущего поля, если там не наша строка.
    void *cand = g_nick_real_ptr.load();
    if (!cand || cand == g_nick_last_real_ptr) {
        void *cur0 = *(void **)((char *)sf + 0x980);
        if (cur0 && cur0 != g_nick_applied_ptr) cand = cur0;
    }
    if (cand && cand != g_nick_last_real_ptr) {
        g_nick_last_real_ptr = cand;
        std::string real = sb_il2str_utf8(cand);
        if (!real.empty() && real != "\xe2\x80\x8b") {
            bool changed_orig = false;
            {
                std::lock_guard<std::mutex> lk(g_nick_mu);
                if (!g_nick_orig_valid.load() || g_nick_orig_utf8 != real) {
                    g_nick_orig_utf8 = real;
                    g_nick_orig_mu = real;
                    g_nick_orig_valid.store(true);
                    changed_orig = true;
                }
            }
            if (changed_orig) {
                std::lock_guard<std::mutex> lk2(g_nick_mu);
                sb_nick_save_locked();
                sb_logf("nick: real name captured ('%s')", real.c_str());
            }
        }
    }

    std::string desired;
    {
        std::lock_guard<std::mutex> lk(g_nick_mu);
        desired = sb_nick_build_locked();
        if (g_nick_dirty.exchange(false)) sb_nick_save_locked();
    }

    void *cur = *(void **)((char *)sf + 0x980);
    if (g_nick_applied_ptr && desired == g_nick_applied_str) {
        if (g_nick_patch_ok && g_nick_override_ptr.load() != g_nick_applied_ptr)
            g_nick_override_ptr.store(g_nick_applied_ptr);
        if (cur != g_nick_applied_ptr) setter(g_nick_applied_ptr);
        g_nick_status.store(2);
        return;
    }
    void *s = str_new(desired.c_str());
    if (!s) { g_nick_status.store(3); return; }
    g_nick_applied_ptr = s;
    g_nick_applied_str = desired;
    if (g_nick_patch_ok) g_nick_override_ptr.store(s);
    setter(s);
    g_nick_status.store(2);
    double now = CFAbsoluteTimeGetCurrent();
    if (now - g_nick_last_log > 1.0) {
        g_nick_last_log = now;
        sb_logf("nick: applied '%s' (patch=%d)", desired.c_str(), g_nick_patch_ok ? 1 : 0);
    }
}

// --- HTTP API: /nick?key=celestia[&name=..&color=RRGGBB&on=1&hide=0&color_on=1&rainbow=0]
static std::string sb_nick_http_get(const std::map<std::string, std::string> &q) {
    bool changed = false;
    {
        std::lock_guard<std::mutex> lk(g_nick_mu);
        auto geti = [&](const char *k, int *out) {
            auto it = q.find(k);
            if (it != q.end() && !it->second.empty()) { *out = atoi(it->second.c_str()); changed = true; }
        };
        int v = 0;
        if (q.find("on") != q.end()) { geti("on", &v); g_nick_on.store(v != 0); }
        if (q.find("hide") != q.end()) { geti("hide", &v); g_nick_hide.store(v != 0); }
        if (q.find("color_on") != q.end()) { geti("color_on", &v); g_nick_color_on.store(v != 0); }
        if (q.find("rainbow") != q.end()) { geti("rainbow", &v); g_nick_rainbow.store(v != 0); }
        auto ri = q.find("rgb");
        if (ri == q.end()) ri = q.find("color");
        if (ri != q.end() && ri->second.size() == 6) {
            unsigned c = 0;
            if (sscanf(ri->second.c_str(), "%x", &c) == 1) { g_nick_rgb.store(c & 0xFFFFFFu); changed = true; }
        }
        auto ni = q.find("name");
        if (ni != q.end()) {
            // оставить только printable ASCII (экранная клавиатура тоже ASCII)
            std::string clean;
            for (unsigned char ch : ni->second) {
                if (ch >= 32 && ch < 127 && clean.size() < SB_NICK_MAX_LEN)
                    clean.push_back((char)ch);
            }
            g_nick_text = clean;
            changed = true;
        }
        if (changed) {
            g_nick_dirty.store(true);
            sb_nick_save_locked();
        }
    }
    std::ostringstream o;
    o << "celestia.fun /nick\n";
    o << "on=" << (g_nick_on.load() ? 1 : 0) << "\n";
    o << "hide=" << (g_nick_hide.load() ? 1 : 0) << "\n";
    o << "color_on=" << (g_nick_color_on.load() ? 1 : 0) << "\n";
    o << "rainbow=" << (g_nick_rainbow.load() ? 1 : 0) << "\n";
    char hex[16];
    snprintf(hex, sizeof(hex), "%06X", g_nick_rgb.load() & 0xFFFFFFu);
    o << "rgb=" << hex << "\n";
    { std::lock_guard<std::mutex> lk(g_nick_mu); o << "name=" << g_nick_text << "\n"; }
    int st = g_nick_status.load();
    o << "status=" << (st == 0 ? "off" : st == 1 ? "waiting" : st == 2 ? "applied" : "failed") << "\n";
    { std::lock_guard<std::mutex> lk(g_nick_mu); o << "original=" << g_nick_orig_mu << "\n"; }
    return o.str();
}

static void sb_nick_persist(void) {
    std::lock_guard<std::mutex> lk(g_nick_mu);
    sb_nick_save_locked();
}
