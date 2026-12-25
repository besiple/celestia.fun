// Identity: client-side custom nickname / color / hide own name.
// Пишет системное поле SystemData.m_strRoleName (static string в static_fields).
//   getter  GetRealName              @0x5304a70 (return static_fields+0x980)
//   setter  set_m_strRoleName        @0x5304aa8 (str x0, [static_fields+0x980] + write barrier)
//   string  il2cpp_string_new        @0x3ede674 (exported)
// Меняет только то, что видим локально (лобби/меню/боевой HUD); на сервер и другим
// игрокам не уходит. Поддерживает rich-text <color=#RRGGBB> (рендерит TextMeshPro).
#include <fstream>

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
    const std::string &name = g_nick_text;
    if (name.empty()) return "\xe2\x80\x8b";
    if (!g_nick_color_on.load()) return name;
    char open[24];
    if (g_nick_rainbow.load()) {
        std::string out;
        float hue = 0.0f;
        size_t i = 0;
        int ncp = 0;
        while (i < name.size()) {
            size_t j = i + 1;
            unsigned char c = (unsigned char)name[i];
            if (c >= 0xF0) j = i + 4;
            else if (c >= 0xE0) j = i + 3;
            else if (c >= 0xC0) j = i + 2;
            if (j > name.size()) j = name.size();
            uint32_t rgb = 0;
            sb_nick_hsv(&rgb, hue);
            snprintf(open, sizeof(open), "<color=#%06X>", rgb);
            out += open;
            out.append(name, i, j - i);
            out += "</color>";
            hue += 27.0f;
            if (hue >= 360.0f) hue -= 360.0f;
            ncp++;
            i = j;
        }
        return out;
    }
    snprintf(open, sizeof(open), "<color=#%06X>", g_nick_rgb.load() & 0xFFFFFFu);
    return std::string(open) + name + "</color>";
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
    // Не трогаем статик-поле, пока IL2CPP-рантайм не поднялся (иначе static_fields == nullptr).
    if (!sb_il2_load() || !g_il2.domain_get) { g_nick_status.store(1); return; }
    if (!g_il2.domain_get()) { g_nick_status.store(1); return; }

    void *(*getter)(void) = (void *(*)(void))((char *)g_uf_base + SB_NICK_RVA_GET_REAL);
    void (*setter)(void *) = (void (*)(void *))((char *)g_uf_base + SB_NICK_RVA_SET_NAME);
    void *(*str_new)(const char *) = (void *(*)(const char *))((char *)g_uf_base + SB_NICK_RVA_STR_NEW);

    // static_fields SystemData должны существовать (заполняются при инициализации класса).
    void *klass = (void *)((char *)g_uf_base + 0x8eb2000ull); // adrp-база из дизасма геттера
    (void)klass;
    void *cur = getter();
    if (cur == nullptr && g_nick_applied_ptr == nullptr) {
        g_nick_status.store(1);
        return;
    }

    if (!on) {
        if (g_nick_applied_ptr && cur == g_nick_applied_ptr) {
            std::string orig;
            { std::lock_guard<std::mutex> lk(g_nick_mu); orig = g_nick_orig_utf8; }
            if (!orig.empty()) setter(str_new(orig.c_str()));
            sb_logf("nick: disabled, restored original");
        }
        g_nick_applied_ptr = nullptr;
        g_nick_applied_str.clear();
        g_nick_status.store(0);
        return;
    }

    // Запоминаем настоящее имя (для восстановления), если игра его выставила/сменила.
    if (cur && cur != g_nick_applied_ptr) {
        std::string real = sb_il2str_utf8(cur);
        if (!real.empty() && real != g_nick_applied_str) {
            // не сохраняем наше же сгенерированное имя как "оригинал"
            bool ours = g_nick_color_on.load() && real.find("<color=#") != std::string::npos;
            bool zw = real == "\xe2\x80\x8b";
            if (!ours && !zw) {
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
                    sb_logf("nick: original name captured ('%s')", real.c_str());
                }
            }
        }
    }

    std::string desired;
    {
        std::lock_guard<std::mutex> lk(g_nick_mu);
        desired = sb_nick_build_locked();
        if (g_nick_dirty.exchange(false)) sb_nick_save_locked();
    }

    if (cur == g_nick_applied_ptr && desired == g_nick_applied_str) {
        g_nick_status.store(2);
        return;
    }
    void *s = str_new(desired.c_str());
    if (!s) { g_nick_status.store(3); return; }
    setter(s);
    g_nick_applied_ptr = s;
    g_nick_applied_str = desired;
    g_nick_status.store(2);
    double now = CFAbsoluteTimeGetCurrent();
    if (now - g_nick_last_log > 1.0) {
        g_nick_last_log = now;
        sb_logf("nick: applied '%s'", desired.c_str());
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
