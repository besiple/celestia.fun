// ESP: чтение сущностей боя через IL2CPP (g_uf_base + экспорты UnityFramework)
// и отрисовка боксов/HP поверх игры через ImGui foreground draw list.
#include <dlfcn.h>
#include <cmath>

static void sb_find_uf_base(void); // определён ниже в celestia.mm

struct SbIl2Api {
    void *(*domain_get)(void);
    void **(*domain_get_assemblies)(void *, size_t *);
    void *(*assembly_get_image)(void *);
    void *(*class_from_name)(void *, const char *, const char *);
    const char *(*class_get_name)(void *);
    const char *(*class_get_namespace)(void *);
    const void *(*class_get_type)(void *);
    void *(*type_get_object)(const void *);
    void *(*class_get_methods)(void *, void **);
    const char *(*method_get_name)(void *);
    uint32_t (*method_get_param_count)(void *);
    uint32_t (*method_get_flags)(void *, uint32_t *);
    const void *(*method_get_return_type)(void *);
    char *(*type_get_name)(const void *);
    void *(*class_get_fields)(void *, void **);
    const char *(*field_get_name)(void *);
    size_t (*field_get_offset)(void *);
    const void *(*field_get_type)(void *);
    uint32_t (*field_get_flags)(void *);
    void *(*class_get_parent)(void *);
    void *(*class_get_element_class)(void *);
    void *(*class_get_method_from_name)(void *, const char *, int);
    void *(*runtime_invoke)(void *, void *, void **, void **);
    uint32_t (*array_length)(void *);
    void *(*object_get_class)(void *);
    void *(*field_static_get_value)(void *, void *);
    void *(*field_get_value_object)(void *, void *);
    bool (*class_is_valuetype)(void *);
    void *(*value_box)(void *, void *);
    void *(*object_unbox)(void *);
};
static SbIl2Api g_il2{};
static std::once_flag g_il2_once;
static bool g_il2_ok = false;

#define SB_IL2(field, off) do { g_il2.field = reinterpret_cast<decltype(g_il2.field)>((char *)g_uf_base + (off)); } while (0)

static bool sb_il2_load(void) {
    std::call_once(g_il2_once, []() {
        sb_find_uf_base();
        if (!g_uf_base) { sb_logf("esp: UnityFramework base not found"); return; }
        SB_IL2(domain_get,                0x3edc7c0ull);
        SB_IL2(domain_get_assemblies,     0x775c11cull);
        SB_IL2(assembly_get_image,        0x3edbd40ull);
        SB_IL2(class_from_name,           0x3edc588ull);
        SB_IL2(class_get_name,            0x3edc6f8ull);
        SB_IL2(class_get_namespace,       0x3edc700ull);
        SB_IL2(class_get_type,            0x3edc770ull);
        SB_IL2(type_get_object,           0x3ede6dcull);
        SB_IL2(class_get_methods,         0x3edc6ecull);
        SB_IL2(method_get_name,           0x3edd9e0ull);
        SB_IL2(method_get_param_count,    0x3eddaacull);
        SB_IL2(method_get_flags,          0x775c448ull);
        SB_IL2(method_get_return_type,    0x3edd5e4ull);
        SB_IL2(type_get_name,             0x775c56cull);
        SB_IL2(class_get_fields,          0x3edc58cull);
        SB_IL2(field_get_name,            0x3edc804ull);
        SB_IL2(field_get_offset,          0x3edc820ull);
        SB_IL2(field_get_type,            0x3edc828ull);
        SB_IL2(field_get_flags,           0x3edc80cull);
        SB_IL2(class_get_parent,          0x3edc708ull);
        SB_IL2(class_get_element_class,   0x775bcd0ull);
        SB_IL2(class_get_method_from_name,0x3edc6f0ull);
        SB_IL2(runtime_invoke,            0x3eddbf4ull);
        SB_IL2(array_length,              0x3edb668ull);
        SB_IL2(object_get_class,          0x3eddae4ull);
        SB_IL2(field_static_get_value,    0x775c254ull);
        SB_IL2(field_get_value_object,    0x775c248ull);
        SB_IL2(class_is_valuetype,        0x3edc720ull);
        SB_IL2(value_box,                 0x775c4bcull);
        SB_IL2(object_unbox,              0x775c4b8ull);
        g_il2_ok = true;
    });
    return g_il2_ok;
}
#undef SB_IL2

static void *sb_esp_find_class(const char *full) {
    if (!g_il2_ok || !full) return nullptr;
    static std::map<std::string, void *> cache;
    std::string f(full);
    auto it = cache.find(f);
    if (it != cache.end()) return it->second;
    void *found = nullptr;
    size_t n = 0;
    void **as = g_il2.domain_get_assemblies(g_il2.domain_get(), &n);
    for (size_t i = 0; as && i < n && !found; i++) {
        void *img = g_il2.assembly_get_image(as[i]);
        if (!img) continue;
        size_t pos = std::string::npos;
        while (true) {
            std::string ns = (pos == std::string::npos) ? "" : f.substr(0, pos);
            std::string nm = (pos == std::string::npos) ? f : f.substr(pos + 1);
            found = g_il2.class_from_name(img, ns.c_str(), nm.c_str());
            if (found || pos == 0) break;
            if (pos == std::string::npos) {
                size_t dot = f.rfind('.');
                if (dot == std::string::npos) break;
                pos = dot;
            } else {
                size_t dot = f.rfind('.', pos - 1);
                if (dot == std::string::npos) { pos = 0; } else pos = dot;
            }
        }
    }
    cache[f] = found;
    return found;
}

static std::string sb_esp_tname(const void *tp) {
    if (!tp || !g_il2.type_get_name) return "?";
    char *nm = g_il2.type_get_name(tp);
    if (!nm) return "?";
    return std::string(nm);
}

static std::string sb_esp_cname(void *obj) {
    if (!obj) return "null";
    void *k = g_il2.object_get_class(obj);
    if (!k) return "?";
    const char *ns = g_il2.class_get_namespace(k);
    const char *nm = g_il2.class_get_name(k);
    return std::string(ns && *ns ? ns : "") + (ns && *ns ? "." : "") + (nm ? nm : "?");
}

static bool sb_esp_is_static_method(void *m) {
    return m && (g_il2.method_get_flags(m, nullptr) & 0x10u) != 0;
}

static void *sb_esp_find_method(void *klass, const char *name, int argc) {
    if (!klass) return nullptr;
    if (argc >= 0) {
        void *m = g_il2.class_get_method_from_name(klass, name, argc);
        if (m) return m;
    }
    void *it = nullptr;
    while (true) {
        void *m = g_il2.class_get_methods(klass, &it);
        if (!m) break;
        const char *mn = g_il2.method_get_name(m);
        if (mn && !strcmp(mn, name)) {
            if (argc < 0 || (int)g_il2.method_get_param_count(m) == argc) return m;
        }
    }
    return nullptr;
}

static void *sb_esp_call(void *m, void *obj, void **params, const char *what) {
    if (!m) { sb_logf("esp: %s: method null", what); return nullptr; }
    if (!obj && !sb_esp_is_static_method(m)) {
        sb_logf("esp: %s: instance method with null this (skip)", what);
        return nullptr;
    }
    void *exc = nullptr;
    void *res = g_il2.runtime_invoke(m, obj, params, &exc);
    if (exc) {
        sb_logf("esp: %s: EXCEPTION (%p)", what, exc);
        return nullptr;
    }
    return res;
}

static void *sb_esp_unbox_ptr(void *res) {
    if (!res || (uintptr_t)res < 0x100000000ull) return nullptr;
    if (g_il2.object_unbox) return g_il2.object_unbox(res);
    return (char *)res + 0x10;
}

// Число/bool из boxed-значения, которое вернул runtime_invoke.
static bool sb_esp_boxed_num(void *res, double *out) {
    if (!res || (uintptr_t)res < 0x100000000ull) return false;
    std::string cn = sb_esp_cname(res);
    void *p = sb_esp_unbox_ptr(res);
    if (!p) return false;
    if (cn == "System.Single") { float v; memcpy(&v, p, 4); *out = v; return true; }
    if (cn == "System.Double") { double v; memcpy(&v, p, 8); *out = v; return true; }
    if (cn == "System.Int32") { int32_t v; memcpy(&v, p, 4); *out = v; return true; }
    if (cn == "System.UInt32") { uint32_t v; memcpy(&v, p, 4); *out = v; return true; }
    if (cn == "System.Int64") { int64_t v; memcpy(&v, p, 8); *out = v; return true; }
    if (cn == "System.UInt64") { uint64_t v; memcpy(&v, p, 8); *out = v; return true; }
    if (cn == "System.Boolean") { uint8_t v; memcpy(&v, p, 1); *out = v; return true; }
    return false;
}

struct SbV3 { float x, y, z; };

static bool sb_esp_boxed_vec3(void *res, SbV3 *out) {
    if (!res || (uintptr_t)res < 0x100000000ull) return false;
    if (sb_esp_cname(res) != "UnityEngine.Vector3") return false;
    void *p = sb_esp_unbox_ptr(res);
    if (!p) return false;
    memcpy(out, p, 12);
    return true;
}

// ---------------------------------------------------------------------------
// Смещения ShowEntity (дамп v0.5.2 + дизасм get_Position@0x20f6e00)
// ---------------------------------------------------------------------------
#define SB_ENT_POS      0x2a4   // Vector3 (x, y, z)
#define SB_ENT_DEATH    0xd5    // bool m_bDeath
#define SB_ENT_CAMP     0xe0    // int m_EntityCampType
#define SB_ENT_BRENDER  0x91    // bool m_bRender
#define SB_ESP_HERO_H   2.0f    // высота модели в мировых координатах (подбирается)

struct SbEspBox {
    float x0, y0, x1, y1;   // ImGui-координаты (поинты)
    float hp, hpmax;
};

static std::mutex g_esp_mu;
static std::vector<SbEspBox> g_esp_boxes;
static std::atomic<int> g_esp_n_enemies(0);
// Бой стабилен (гейт устоялся) — можно безопасно рендерить Metal-оверлей.
// Ставится тиком (main thread), читается render-потоком (GFX worker) в sb_maybe_render.
// Во время перехода лобби->матч = false -> рендер-пасс оверлея пропускается (фикс краша Metal).
static std::atomic<bool> g_esp_overlay_ok(false);

struct SbEspCtx {
    bool ready = false;
    void *m_get_bm = nullptr;
    void *m_get_main = nullptr;
    void *m_w2s = nullptr;
    void *m_tot_hp = nullptr;
    void *m_tot_hpmax = nullptr;
    void *screen_cls = nullptr;
    void *m_scr_w = nullptr;
    void *m_scr_h = nullptr;
    void *bm_cls = nullptr;
    void *m_get_all = nullptr;
    int uw = 0, uh = 0;
};
static SbEspCtx g_esp_ctx;

static bool sb_esp_init_ctx(void) {
    if (g_esp_ctx.ready) return true;
    if (!sb_il2_load()) return false;
    void *bd = sb_esp_find_class("BattleData");
    if (bd) g_esp_ctx.m_get_bm = sb_esp_find_method(bd, "get_battleManager", 0);
    void *se = sb_esp_find_class("ShowEntity");
    if (se) {
        g_esp_ctx.m_tot_hp = sb_esp_find_method(se, "GetTotalHp", 0);
        g_esp_ctx.m_tot_hpmax = sb_esp_find_method(se, "GetTotalMaxHp", 0);
    }
    void *cc = sb_esp_find_class("UnityEngine.Camera");
    if (cc) {
        g_esp_ctx.m_get_main = sb_esp_find_method(cc, "get_main", 0);
        g_esp_ctx.m_w2s = sb_esp_find_method(cc, "WorldToScreenPoint", 1);
    }
    void *sc = sb_esp_find_class("UnityEngine.Screen");
    if (sc) {
        g_esp_ctx.screen_cls = sc;
        g_esp_ctx.m_scr_w = sb_esp_find_method(sc, "get_width", 0);
        g_esp_ctx.m_scr_h = sb_esp_find_method(sc, "get_height", 0);
    }
    static bool init_logged = false;
    if (!init_logged) {
        init_logged = true;
        sb_logf("esp: init get_bm=%p get_main=%p w2s=%p hp=%p hpmax=%p scr=%dx%d method=%p/%p",
                g_esp_ctx.m_get_bm, g_esp_ctx.m_get_main, g_esp_ctx.m_w2s, g_esp_ctx.m_tot_hp,
                g_esp_ctx.m_tot_hpmax, g_esp_ctx.uw, g_esp_ctx.uh,
                g_esp_ctx.m_scr_w, g_esp_ctx.m_scr_h);
    }
    g_esp_ctx.ready = (g_esp_ctx.m_get_bm && g_esp_ctx.m_get_main && g_esp_ctx.m_w2s);
    return g_esp_ctx.ready;
}

static void sb_esp_screen_dims(int *w, int *h) {
    if (g_esp_ctx.uw <= 0 || g_esp_ctx.uh <= 0) {
        double v = 0;
        if (g_esp_ctx.m_scr_w && sb_esp_boxed_num(sb_esp_call(g_esp_ctx.m_scr_w, nullptr, nullptr, "Screen.get_width"), &v))
            g_esp_ctx.uw = (int)v;
        if (g_esp_ctx.m_scr_h && sb_esp_boxed_num(sb_esp_call(g_esp_ctx.m_scr_h, nullptr, nullptr, "Screen.get_height"), &v))
            g_esp_ctx.uh = (int)v;
    }
    *w = g_esp_ctx.uw > 0 ? g_esp_ctx.uw : 1645;
    *h = g_esp_ctx.uh > 0 ? g_esp_ctx.uh : 760;
}

// Класс — герой (ShowPlayer / ShowSelfPlayer / ShowOmnipotenceFighter / наследники).
static bool sb_esp_hero_class(void *cls) {
    static std::map<void *, bool> cache;
    auto it = cache.find(cls);
    if (it != cache.end()) return it->second;
    bool hero = false;
    void *c = cls;
    for (int i = 0; i < 10 && c; i++) {
        const char *nm = g_il2.class_get_name(c);
        if (nm && (!strcmp(nm, "ShowPlayer") || !strcmp(nm, "ShowSelfPlayer") ||
                   !strcmp(nm, "ShowOmnipotenceFighter") || !strcmp(nm, "ShowFakeAI") ||
                   !strcmp(nm, "ShowFakeAIPlayer"))) { hero = true; break; }
        c = g_il2.class_get_parent(c);
    }
    cache[cls] = hero;
    return hero;
}

static bool sb_esp_project(void *cam, float wx, float wy, float wz, SbV3 *out) {
    SbV3 in{ wx, wy, wz };
    void *params[1] = { &in };   // value-type аргумент передаётся указателем на сырое значение
    void *res = sb_esp_call(g_esp_ctx.m_w2s, cam, params, "W2S");
    return sb_esp_boxed_vec3(res, out);
}

static std::atomic<int> g_esp_dbg_left(0);

// Валидный heap-указатель IL2CPP: не null, не мелкое мусорное значение, выровнен.
// Всё, что не прошло проверку, НЕ dereference'им и не передаём в игру.
static bool sb_esp_ptr_ok(const void *p) {
    return p && (uintptr_t)p >= 0x100000000ull && ((uintptr_t)p & 0x7ull) == 0;
}

// ---------------------------------------------------------------------------
// Гейт стабилизации (фикс краша при переходе лобби->матч с включённым ESP).
// Пока бой грузится, BattleManager и его коллекции сущностей в транзитном
// состоянии: любой вызов/ чтение могут дать segfault. Поэтому:
//   1) BM должен быть одним и тем же не-null объектом ~3 c подряд;
//   2) затем GetAllEntities должен отдавать валидный список ~0.5 c подряд;
//   3) затем набор героев должен быть непустым ~0.2 c подряд.
// Любой сбой (null/исключение/мусор) — понижаем гейт, чистим боксы, выходим.
// Состояние защищено g_esp_gate_mu: tick живёт в main-потоке, sb_esp_reset
// может вызываться из render-потока.
// ---------------------------------------------------------------------------
static std::mutex g_esp_gate_mu;
static void *g_esp_bm_seen = nullptr;
static int g_esp_bm_age = 0;      // тиков с тем же BM
static int g_esp_list_age = 0;    // тиков подряд с валидным списком сущностей
static int g_esp_hero_age = 0;    // тиков подряд с непустым набором героев
static bool g_esp_fail_logged = false;

#define SB_ESP_BM_SETTLE_TICKS   90   // ~3 c при 30 Гц
#define SB_ESP_LIST_SETTLE_TICKS 15   // ~0.5 c при 30 Гц
#define SB_ESP_HERO_SETTLE_TICKS 6    // ~0.2 c при 30 Гц

static void sb_esp_fail(const char *what) {
    if (!g_esp_fail_logged) {
        g_esp_fail_logged = true;
        sb_logf("esp: %s (gate reset, ESP suppressed until stable)", what);
    }
}

static void sb_esp_clear_boxes(void) {
    g_esp_overlay_ok.store(false);
    std::lock_guard<std::mutex> lk(g_esp_mu);
    g_esp_boxes.clear();
    g_esp_n_enemies.store(0);
}

static void sb_esp_gate_reset(void) {
    std::lock_guard<std::mutex> lk(g_esp_gate_mu);
    g_esp_bm_seen = nullptr;
    g_esp_bm_age = 0;
    g_esp_list_age = 0;
    g_esp_hero_age = 0;
    g_esp_fail_logged = false;
}

// Понижаем гейт до "список ещё не устоялся" (BM остался тем же — не ждём 3 c заново).
static void sb_esp_gate_demote_list(void) {
    std::lock_guard<std::mutex> lk(g_esp_gate_mu);
    g_esp_list_age = 0;
    g_esp_hero_age = 0;
}

static void sb_esp_gate_demote_hero(void) {
    std::lock_guard<std::mutex> lk(g_esp_gate_mu);
    g_esp_hero_age = 0;
}

static void sb_esp_tick(void) {
    if (!g_esp_ctx.ready && !sb_esp_init_ctx()) return;

    // --- 1) BattleManager. В лобби его нет (или он мусорный) — никаких вызовов
    // в игру, кроме самого статического геттера, и боксы пустые. ---
    void *bm = sb_esp_call(g_esp_ctx.m_get_bm, nullptr, nullptr, "get_battleManager");
    if (!sb_esp_ptr_ok(bm)) {
        sb_esp_gate_reset();
        sb_esp_clear_boxes();
        return;
    }

    // --- 2) Гейт: один и тот же не-null BM SB_ESP_BM_SETTLE_TICKS кадров подряд. ---
    bool bm_settled = false;
    {
        std::lock_guard<std::mutex> lk(g_esp_gate_mu);
        if (bm != g_esp_bm_seen) {
            g_esp_bm_seen = bm;
            g_esp_bm_age = 1;
            g_esp_list_age = 0;
            g_esp_hero_age = 0;
            g_esp_fail_logged = false;
        } else if (g_esp_bm_age < SB_ESP_BM_SETTLE_TICKS) {
            g_esp_bm_age++;
        }
        bm_settled = (g_esp_bm_age >= SB_ESP_BM_SETTLE_TICKS);
    }
    if (!bm_settled) {
        sb_esp_clear_boxes();
        return;
    }

    // --- 3) GetAllEntities (метод ищем по классу уже проверенного BM). ---
    void *bmcls = g_il2.object_get_class(bm);
    if (!bmcls) {
        sb_esp_fail("object_get_class(bm) null");
        sb_esp_gate_demote_list();
        sb_esp_clear_boxes();
        return;
    }
    if (bmcls != g_esp_ctx.bm_cls) {
        g_esp_ctx.bm_cls = bmcls;
        g_esp_ctx.m_get_all = sb_esp_find_method(bmcls, "GetAllEntities", 0);
    }
    if (!g_esp_ctx.m_get_all) { sb_esp_clear_boxes(); return; }

    void *list = sb_esp_call(g_esp_ctx.m_get_all, bm, nullptr, "GetAllEntities");
    if (!sb_esp_ptr_ok(list)) {
        sb_esp_fail("GetAllEntities: bad list");
        sb_esp_gate_demote_list();
        sb_esp_clear_boxes();
        return;
    }
    // List<T>: _items при 0x10, _size при 0x18; массив: max_length при 0x18, data при 0x20.
    void *items = *(void **)((char *)list + 0x10);
    int size = *(int *)((char *)list + 0x18);
    if (!sb_esp_ptr_ok(items)) {
        sb_esp_fail("list: bad _items");
        sb_esp_gate_demote_list();
        sb_esp_clear_boxes();
        return;
    }
    int max_len = *(int *)((char *)items + 0x18);
    void **data = (void **)((char *)items + 0x20);
    if (size <= 0 || size > 5000 || size > max_len) {
        sb_esp_fail("list: implausible size/data");
        sb_esp_gate_demote_list();
        sb_esp_clear_boxes();
        return;
    }

    // --- 4) Список должен быть валидным SB_ESP_LIST_SETTLE_TICKS подряд. ---
    bool list_settled = false;
    {
        std::lock_guard<std::mutex> lk(g_esp_gate_mu);
        g_esp_list_age++;
        list_settled = (g_esp_list_age >= SB_ESP_LIST_SETTLE_TICKS);
    }
    if (!list_settled) {
        sb_esp_clear_boxes();
        return;
    }

    // --- 5) Камера (не null и валидный heap-указатель). ---
    void *cam = sb_esp_call(g_esp_ctx.m_get_main, nullptr, nullptr, "Camera.get_main");
    if (!sb_esp_ptr_ok(cam)) {
        sb_esp_fail("Camera.get_main: bad camera");
        sb_esp_gate_demote_list();
        sb_esp_clear_boxes();
        return;
    }

    int uw = 0, uh = 0;
    sb_esp_screen_dims(&uw, &uh);
    float disp_w = g_disp_w.load(), disp_h = g_disp_h.load();
    if (disp_w < 32.0f || disp_h < 32.0f) { disp_w = 844.0f; disp_h = 390.0f; }
    float kx = disp_w / (float)uw, ky = disp_h / (float)uh;

    // --- 6) Обход сущностей: каждый указатель валидируется до чтения полей. ---
    struct Hero { void *o; float x, y, z; int camp; bool self; bool dead; };
    Hero heroes[24];
    int nh = 0, self_camp = -12345;
    for (int i = 0; i < size && nh < 24; i++) {
        void *o = data[i];
        if (!sb_esp_ptr_ok(o)) continue;
        void *oc = g_il2.object_get_class(o);
        if (!oc) continue;
        if (!sb_esp_hero_class(oc)) continue;
        const char *nm = g_il2.class_get_name(oc);
        bool self = nm && !strcmp(nm, "ShowSelfPlayer");
        int camp = *(int *)((char *)o + SB_ENT_CAMP);
        uint8_t dead = *(uint8_t *)((char *)o + SB_ENT_DEATH);
        float px = *(float *)((char *)o + SB_ENT_POS);
        float py = *(float *)((char *)o + SB_ENT_POS + 4);
        float pz = *(float *)((char *)o + SB_ENT_POS + 8);
        if (!std::isfinite(px) || !std::isfinite(py) || !std::isfinite(pz)) continue;
        if (self) self_camp = camp;
        heroes[nh++] = { o, px, py, pz, camp, self, dead != 0 };
    }

    // --- 7) Герои должны быть непусты SB_ESP_HERO_SETTLE_TICKS подряд. ---
    if (nh == 0) {
        sb_esp_gate_demote_hero();
        sb_esp_clear_boxes();
        return;
    }
    bool hero_settled = false;
    {
        std::lock_guard<std::mutex> lk(g_esp_gate_mu);
        g_esp_hero_age++;
        hero_settled = (g_esp_hero_age >= SB_ESP_HERO_SETTLE_TICKS);
    }
    if (!hero_settled) {
        sb_esp_clear_boxes();
        return;
    }
    g_esp_fail_logged = false; // тик полностью прошёл — сбрасываем флаг лога ошибок

    int dbg = g_esp_dbg_left.exchange(0);
    if (dbg > 0) {
        sb_logf("esp: tick list=%p size=%d heroes=%d self_camp=%d disp=%.0fx%.0f unity=%dx%d k=%.3f,%.3f",
                list, size, nh, self_camp, disp_w, disp_h, uw, uh, kx, ky);
        for (int i = 0; i < nh && i < 8; i++) {
            Hero &h = heroes[i];
            SbV3 f{0, 0, 0}, hd{0, 0, 0};
            bool okf = sb_esp_project(cam, h.x, h.y, h.z, &f);
            bool okh = sb_esp_project(cam, h.x, h.y + SB_ESP_HERO_H, h.z, &hd);
            sb_logf("esp:  hero[%d] %p self=%d dead=%d camp=%d world=(%.2f,%.2f,%.2f) feet=%d(%.1f,%.1f,%.1f) head=%d(%.1f,%.1f,%.1f)",
                    i, h.o, h.self, h.dead, h.camp, h.x, h.y, h.z,
                    okf, f.x, f.y, f.z, okh, hd.x, hd.y, hd.z);
        }
    }

    std::vector<SbEspBox> out;
    int nen = 0;
    for (int i = 0; i < nh; i++) {
        Hero &h = heroes[i];
        if (h.self || h.dead) continue;
        if (self_camp != -12345 && h.camp == self_camp) continue; // союзник
        if (h.camp <= 0) continue; // невалидный/нейтральный лагерь — фантомный бокс в центре карты (camp=-3, world=0,0,0)
        SbV3 feet{0, 0, 0}, head{0, 0, 0};
        if (!sb_esp_project(cam, h.x, h.y, h.z, &feet)) continue;
        if (!sb_esp_project(cam, h.x, h.y + SB_ESP_HERO_H, h.z, &head)) continue;
        if (!std::isfinite(feet.x) || !std::isfinite(feet.y) || !std::isfinite(feet.z) ||
            !std::isfinite(head.x) || !std::isfinite(head.y) || !std::isfinite(head.z)) continue;
        if (feet.z <= 0.05f || head.z <= 0.05f) continue; // за камерой
        float fx = feet.x * kx, fy = disp_h - feet.y * ky;
        float hx = head.x * kx, hy = disp_h - head.y * ky;
        if (!std::isfinite(fx) || !std::isfinite(fy) || !std::isfinite(hx) || !std::isfinite(hy)) continue;
        float top = std::min(fy, hy), bot = std::max(fy, hy);
        float bh = bot - top;
        if (bh < 4.0f || bh > disp_h * 2.0f) {
            if (dbg > 0) sb_logf("esp:  skip box hero[%d] %s bh=%.1f feet=(%.1f,%.1f) head=(%.1f,%.1f)", i, sb_esp_cname(h.o).c_str(), bh, fx, fy, hx, hy);
            continue;
        }
        double hp = 0, hpmax = 0;
        if (g_esp_ctx.m_tot_hp) sb_esp_boxed_num(sb_esp_call(g_esp_ctx.m_tot_hp, h.o, nullptr, "GetTotalHp"), &hp);
        if (g_esp_ctx.m_tot_hpmax) sb_esp_boxed_num(sb_esp_call(g_esp_ctx.m_tot_hpmax, h.o, nullptr, "GetTotalMaxHp"), &hpmax);
        if (hpmax <= 0.0 || !std::isfinite(hp) || !std::isfinite(hpmax)) continue; // нет данных о HP — не рисуем пустой бокс
        float cx = (fx + hx) * 0.5f;
        float bw = bh * 0.55f;
        SbEspBox b;
        b.x0 = cx - bw * 0.5f; b.x1 = cx + bw * 0.5f;
        b.y0 = top; b.y1 = bot;
        b.hp = (float)hp; b.hpmax = (float)hpmax;
        out.push_back(b);
        nen++;
    }
    g_esp_n_enemies.store(nen);
    {
        std::lock_guard<std::mutex> lk(g_esp_mu);
        g_esp_boxes.swap(out);
    }
    g_esp_overlay_ok.store(true); // бой устоялся — оверлей можно рендерить
}

static void sb_esp_reset(void) {
    // Сбрасываем и гейт стабилизации (мог вызваться из render-потока — под мьютексом).
    {
        std::lock_guard<std::mutex> lk(g_esp_gate_mu);
        g_esp_bm_seen = nullptr;
        g_esp_bm_age = 0;
        g_esp_list_age = 0;
        g_esp_hero_age = 0;
        g_esp_fail_logged = false;
    }
    g_esp_overlay_ok.store(false);
    std::lock_guard<std::mutex> lk(g_esp_mu);
    g_esp_boxes.clear();
    g_esp_n_enemies.store(0);
    g_esp_dbg_left.store(1);
}

// Отрисовка поверх игры (вызывается в render-фазе ImGui, уже внутри NewFrame..Render).
static void sb_esp_draw(void) {
    if (!g_esp.load()) return;
    std::vector<SbEspBox> boxes;
    {
        std::lock_guard<std::mutex> lk(g_esp_mu);
        boxes = g_esp_boxes;
    }
    if (boxes.empty()) return;
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    const ImU32 col_box = ImGui::ColorConvertFloat4ToU32(g_esp_col_box);
    const ImU32 col_corner = ImGui::ColorConvertFloat4ToU32(g_esp_col_corner);
    const float thick = g_esp_thick;
    const float scale = g_esp_scale;
    const bool hpbar = g_esp_hpbar.load();

    // Масштабируем боксы вокруг центра (кастом размер). Мусорные/NaN/inf/вырожденные
    // боксы пропускаем — рисуем только осмысленную геометрию.
    if (!std::isfinite(scale) || scale <= 0.0f || !std::isfinite(thick) || thick < 0.0f) return;
    struct SBB { ImVec2 p0, p1; float hp, hpmax; };
    std::vector<SBB> sb;
    sb.reserve(boxes.size());
    for (const SbEspBox &b : boxes) {
        if (!std::isfinite(b.x0) || !std::isfinite(b.x1) || !std::isfinite(b.y0) || !std::isfinite(b.y1)) continue;
        if (!std::isfinite(b.hp) || !std::isfinite(b.hpmax) || b.hpmax <= 0.0f) continue;
        float cx = (b.x0 + b.x1) * 0.5f, cy = (b.y0 + b.y1) * 0.5f;
        float hw = (b.x1 - b.x0) * 0.5f * scale;
        float hh = (b.y1 - b.y0) * 0.5f * scale;
        if (!std::isfinite(hw) || !std::isfinite(hh) || hw <= 0.0f || hh <= 0.0f) continue;
        if (std::fabs(cx) > 100000.0f || std::fabs(cy) > 100000.0f) continue; // мусор
        sb.push_back({ ImVec2(cx - hw, cy - hh), ImVec2(cx + hw, cy + hh), b.hp, b.hpmax });
    }
    if (sb.empty()) return;

    // Линии к врагам (от низа экрана по центру к низу бокса)
    if (g_esp_lines.load()) {
        ImGuiIO &io = ImGui::GetIO();
        ImVec2 anchor(io.DisplaySize.x * 0.5f, io.DisplaySize.y - 2.0f);
        ImU32 lcol = ImGui::ColorConvertFloat4ToU32(
            ImVec4(g_esp_col_box.x, g_esp_col_box.y, g_esp_col_box.z, 0.43f));
        for (const SBB &s : sb)
            dl->AddLine(anchor, ImVec2((s.p0.x + s.p1.x) * 0.5f, s.p1.y), lcol, 1.4f);
    }

    for (const SBB &s : sb) {
        ImVec2 p0 = s.p0, p1 = s.p1;
        float w = p1.x - p0.x, h = p1.y - p0.y;
        dl->AddRectFilled(ImVec2(p0.x - 2.0f, p0.y - 2.0f), ImVec2(p1.x + 2.0f, p1.y + 2.0f), IM_COL32(0, 0, 0, 60), 3.0f);
        dl->AddRect(p0, p1, col_box, 2.0f, 0, thick);
        float cl = std::min(w, h) * 0.28f;
        float ct = thick + 0.6f;
        dl->AddLine(ImVec2(p0.x, p0.y), ImVec2(p0.x + cl, p0.y), col_corner, ct);
        dl->AddLine(ImVec2(p0.x, p0.y), ImVec2(p0.x, p0.y + cl), col_corner, ct);
        dl->AddLine(ImVec2(p1.x, p0.y), ImVec2(p1.x - cl, p0.y), col_corner, ct);
        dl->AddLine(ImVec2(p1.x, p0.y), ImVec2(p1.x, p0.y + cl), col_corner, ct);
        dl->AddLine(ImVec2(p0.x, p1.y), ImVec2(p0.x + cl, p1.y), col_corner, ct);
        dl->AddLine(ImVec2(p0.x, p1.y), ImVec2(p0.x, p1.y - cl), col_corner, ct);
        dl->AddLine(ImVec2(p1.x, p1.y), ImVec2(p1.x - cl, p1.y), col_corner, ct);
        dl->AddLine(ImVec2(p1.x, p1.y), ImVec2(p1.x, p1.y - cl), col_corner, ct);
        // HP-бар над боксом — только если включён отдельным тумблером
        if (hpbar) {
            float bw = std::max(w, 26.0f), bh = 5.0f;
            float bx = (p0.x + p1.x - bw) * 0.5f, by = p0.y - bh - 5.0f;
            float frac = s.hpmax > 0.0f ? std::max(0.0f, std::min(1.0f, s.hp / s.hpmax)) : 0.0f;
            dl->AddRectFilled(ImVec2(bx - 1.5f, by - 1.5f), ImVec2(bx + bw + 1.5f, by + bh + 1.5f), IM_COL32(0, 0, 0, 180), 2.5f);
            dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bw, by + bh), IM_COL32(46, 34, 58, 230), 1.5f);
            ImU32 hpc = frac > 0.5f ? IM_COL32(255, 105, 160, 255) : (frac > 0.25f ? IM_COL32(255, 172, 92, 255) : IM_COL32(255, 70, 70, 255));
            if (frac > 0.0f) dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bw * frac, by + bh), hpc, 1.5f);
        }
    }
}
