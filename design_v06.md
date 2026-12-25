# celestia.fun UI — Design v0.6 «Nebula & Heart»

Redesign of the overlay menu for ImGui 1.93.2 + Metal. Constraints honored:
existing fonts only (LiberationSans @13.5 / @17 via `PushFont` scaling), no new asset
files, no behavior changes (same IDs, same atomics, same controls), touch-first targets.

Direction: the window becomes a small **nebula** — deep indigo space, slow aurora
drift, twinkling stars — with the gold/rose heart branding floating on top. Everything
soft, glowing, and alive, but quiet enough to play over.

---

## 1. Color palette

Keep `SB_GOLD` and `SB_ROSE` **unchanged** (in-flight work may reference them).
Add new tokens; rename/retune `SB_DIM` into a two-level text ramp.

```cpp
// --- existing (do not touch values) ---
static const ImVec4 SB_GOLD = ImVec4(1.00f, 0.83f, 0.45f, 1.00f); // #FFD373
static const ImVec4 SB_ROSE = ImVec4(1.00f, 0.42f, 0.62f, 1.00f); // #FF6B9E

// --- new / retuned ---
static const ImVec4 SB_VIOLET = ImVec4(0.55f, 0.36f, 1.00f, 1.00f); // #8C5CFF  pill, borders, aurora
static const ImVec4 SB_MINT   = ImVec4(0.45f, 0.95f, 0.78f, 1.00f); // #73F2C7  aurora hint, LIVE dot
static const ImVec4 SB_TEXT   = ImVec4(0.949f, 0.933f, 0.980f, 1);  // #F2EEFA  body text
static const ImVec4 SB_DIM    = ImVec4(0.655f, 0.624f, 0.741f, 1);  // #A79FBD  secondary labels (was #9489AD)
static const ImVec4 SB_FAINT  = ImVec4(0.431f, 0.400f, 0.522f, 1);  // #6E6685  micro/disabled
```

| Token | Hex | Alpha usage | Where |
|---|---|---|---|
| SB_GOLD | `#FFD373` | 1.0 | brand, page title, active tab text, slider value, drone ON |
| SB_ROSE | `#FF6B9E` | 1.0 / 0.35–0.9 glow | toggle ON, pill accent bar, slider fill, heart, shimmer |
| SB_VIOLET | `#8C5CFF` | 0.18–0.55 | pill fill, window border, track border, aurora blob #1, hairlines |
| SB_MINT | `#73F2C7` | 0.03 aurora / 0.9 dot | aurora blob #3, status "live" dot |
| Window bg | `#0B0817` @0.965 | | ImGuiCol_WindowBg |
| Sidebar/panel | `#120E1D` @0.92 | | sidebar child bg |
| Frame/track | `#1E1830` @0.90 | | FrameBg, toggle OFF track, slider track |

### Gradients (all fakeable with draw-list)

| ID | From → To | Use |
|---|---|---|
| G1 pill | `#8C5CFF` @0.50 → `#FF6B9E` @0.38, horizontal | active tab pill |
| G2 toggle | `#7A4DFF` → `#FF6B9E` | toggle ON track (solid lerp by t, see §4) |
| G3 slider | `#FF6B9E` → `#FFD373` | slider fill |
| G4 aurora | blobs `#8C5CFF` @0.055, `#FF6B9E` @0.050, `#73F2C7` @0.028 | window background |
| G5 edge bloom | `#FF6B9E` @0.05 → 0.02 → 0.01 (3 nested rects) | glow outside window (foreground DL) |

Corner-bleed note: aurora/blob rects are square but window bg is 0.965 opaque and blobs
are clipped to the window rect with `PushClipRect`; at α≤0.07 any corner spill over the
game is ~0.3% tint — invisible. No rounded-clip needed.

---

## 2. Layout & spacing

Window **392×222** (was 218 — the extra 4 pt buys the header), min 320×190, centered,
`WindowRounding 16`, 1 px border `#8C5CFF` @0.40. Structure (top→bottom):

```
┌────────────────────────────────────────────────┐
│  ♥ celestia.fun                       (v0.6)   │  header 34 pt
│▔▔▔▔▔▔▔▔▔▔ shimmer hairline ▔▔▔▔▔▔▔▔▔▔▔▔▔▔▔▔▔│
│ VISUAL │ Visual                                │
│ DEBUG  │ camera & hero ESP                     │  content
│ SKINS  │ ▔▔ shimmer ▔▔                         │
│ FILES  │ ● C A M E R A                         │
│        │ [●——] Drone View        FOV ──●── 62  │
│        │ ● H E R O E S                         │
│        │ [●——] ESP        box on enemies       │
│▔▔▔▔▔▔▔▔ shimmer hairline ▔▔▔▔▔▔▔▔▔▔▔▔▔▔▔▔▔▔▔│
│ pid 4242   ● drone on                    hide  │  status 24 pt
└────────────────────────────────────────────────┘
```

| Element | Value |
|---|---|
| Header | 34 pt tall, full width. Heart s=6 at x=16, vertically centered; brand 15 pt at x=28; version chip right-aligned (rounded 8, border `#8C5CFF`@0.35, pad 5×2, text 10 pt SB_FAINT, runtime version string). |
| Sidebar | 92 pt wide (tabs only — brand moved to header). Bg `#120E1D`@0.92, no child border; right edge = 1 px hairline `#8C5CFF`@0.22. Tabs top-aligned, spacer 8 pt above first slot. |
| Tab slots | 26 pt tall, gap 3 pt, pill inset 5 pt each side, pill rounding 13 (full pill). |
| Content | padding: left 14, right 12, top 10. Page title 16 pt SB_GOLD, subtitle 10.5 pt SB_FAINT below, shimmer divider, 8 pt gap, then sections. |
| Section header | 22 pt row: 3 px SB_ROSE dot + spaced-caps label 10.5 pt SB_FAINT; 6 pt below. |
| Toggle rows | 30 pt tall (≥ touch minimum). |
| Status bar | 24 pt, shimmer hairline on top, x-padding 12: left `pid %d` 10.5 pt SB_FAINT; then mint dot 4.5 px + `drone on` 11 pt (SB_GOLD pulsing when on, SB_FAINT off); right `hide` ghost button 11 pt. |
| Rounding | window 16 · frames/buttons 9 · pill 13 · popups 10 · scrollbar 3 (size 6) · slider grab = circle. |
| Style vars | `ItemSpacing (8,6)`, `ItemInnerSpacing (6,5)`, `FramePadding (10,5)`, `IndentSpacing 16`, `WindowPadding (0,0)`. |

Content that overflows (ESP on + Box style open) scrolls — scrollbar is styled thin
(6 px, `#8C5CFF`@0.45 grab, rose on hover).

**Header drag (optional, phase 2):** with `ImGuiWindowFlags_NoTitleBar` the window loses
title-bar dragging. If drag is wanted, track mouse-down on the header rect and each frame
`SetNextWindowPos(mouse + offset, ImGuiCond_Always)`; release on mouse-up. ~8 lines.
Fallback if it fights the in-flight work: keep the default title bar (it already has the
animated TitleBgActive) and skip the custom header.

---

## 3. Typography

One font file, regular weight only → **no bold**. Hierarchy comes from size, color,
tracking and glow. All sizes via `ImGui::PushFont(g_font_text, SIZE)` / `g_font_title`.

| Level | Size | Color | Treatment |
|---|---|---|---|
| Brand `celestia` + `.fun` | 15 pt | SB_GOLD + SB_ROSE | heart left, halo; `.fun` same line, SameLine(0,1) |
| Page title | 16 pt | SB_GOLD | one per tab |
| Page subtitle | 10.5 pt | SB_FAINT | e.g. "camera & hero ESP" |
| Section header | 10.5 pt | SB_FAINT | UPPERCASE with 2-space tracking ("C A M E R A"), rose dot before |
| Body / labels | 13.5 pt | SB_TEXT | toggles, rows |
| Secondary | 11 pt | SB_DIM | hints ("box on enemies", "20-100") |
| Micro | 10.5 pt | SB_FAINT | pid, version chip, status |
| Slider value | 11 pt | SB_GOLD | right-aligned next to track |

```cpp
static void sb_section(const char *name) { // "Camera" -> "● C A M E R A"
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::GetWindowDrawList()->AddCircleFilled(
        ImVec2(p.x + 2.0f, p.y + 7.0f), 1.8f, ImGui::GetColorU32(SB_ROSE), 8);
    std::string spaced;
    for (const char *c = name; *c; ++c) { if (c != name) spaced += ' '; spaced += toupper(*c); }
    ImGui::SetCursorPosX(p.x - ImGui::GetCursorPosX() + 9.0f);
    if (g_font_text) ImGui::PushFont(g_font_text, 10.5f);
    ImGui::TextColored(SB_FAINT, "%s", spaced.c_str());
    if (g_font_text) ImGui::PopFont();
    ImGui::Dummy(ImVec2(0, 4));
}
```

---

## 4. Components

### 4.1 Tabs + sliding pill

Keep the 4 vertical text tabs and the sliding pill; upgrade the pill from flat violet to
a gradient capsule with a breathing glow and overshoot motion (§5).

```cpp
// inside sb_draw_ui tab block:
float py = tabs_base.y + g_pill_slot * (slot_h + slot_gap);
ImVec2 p0(tabs_base.x + 5, py), p1(tabs_base.x + side_w - 5, py + slot_h);
// breathing outer glow
float ga = 0.07f + 0.035f * sinf(t * 2.4f);
sdl->AddRectFilled(p0 - ImVec2(3,3), p1 + ImVec2(3,3),
                   IM_COL32(255,107,158, (int)(ga*255*open_e)), 16.0f);
// capsule: solid lerp + top highlight (MultiColor can't round corners)
ImVec4 pf(0.55f, 0.36f, 1.0f, 0.50f); // G1 mid; lerp toward rose by hover
sdl->AddRectFilled(p0, p1, ImGui::GetColorU32(pf), 13.0f);
sdl->AddLine(p0 + ImVec2(8,1), p1 - ImVec2(8,1), IM_COL32(255,255,255,26), 1.0f);
// rose accent bar
sdl->AddRectFilled(p0 + ImVec2(2.5f, 5), p0 + ImVec2(5.5f, slot_h - 5),
                   IM_COL32(255,107,158, (int)(255*open_e)), 1.5f);
```

Text: active = SB_GOLD 13 pt; inactive = SB_DIM; hover lerps toward SB_TEXT in 120 ms
(keep the existing `g_tab_hover[i]` damper, retune `dt*14` → `dt*18`). Text x-offset 15.

### 4.2 Toggle `sb_toggle2` — spring knob, gradient track, heart in knob

Size 40×22 (was 34×18), row 30 pt. OFF: track `#1E1830`@0.95 + 1 px border
`#8C5CFF`@0.28 (hover 0.45). ON: track = lerp(`#7A4DFF`,`#FF6B9E`, t) solid + 1 px top
inner highlight `#FFFFFF`@0.10 (6→34 px inset). Knob: white 17 px, soft shadow, and when
ON a **tiny rose heart (s=3) fades in inside the knob** — the brand delight. Halo behind
knob when ON: `#FF6B9E`@0.18 pulsing ±20% at 1.5 Hz.

```cpp
struct SbSwState { float pos = 0.0f, vel = 0.0f; }; // replace "float *anim"

static bool sb_toggle2(const char *label, const char *id, bool *v, SbSwState *st) {
    ImGuiIO &io = ImGui::GetIO();
    float dt = std::min(io.DeltaTime, 1.0f/30.0f);
    float tnow = (float)io.Framerate > 0 ? (float)ImGui::GetTime() : 0; (void)tnow;
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 pos = ImGui::GetCursorScreenPos();
    const float w = 40, h = 22, gap = 9;
    ImVec2 lsz = ImGui::CalcTextSize(label);
    float row_h = std::max(h, lsz.y) + 8.0f;
    ImGui::InvisibleButton(id, ImVec2(w + gap + lsz.x + 6.0f, row_h));
    bool clicked = ImGui::IsItemClicked(), hov = ImGui::IsItemHovered();
    if (clicked) *v = !*v;

    // spring: k=280 c=24 -> ~5% overshoot, settles < 350 ms
    float target = *v ? 1.0f : 0.0f;
    st->vel += (target - st->pos) * 280.0f * dt;
    st->pos += st->vel * dt;
    st->vel *= expf(-24.0f * dt);
    float t = st->pos;                              // overshoots [0,1] on purpose
    float tc = fmaxf(-0.10f, fminf(1.10f, t));      // clamp knob travel

    float top = pos.y + (row_h - h) * 0.5f;
    ImVec2 a(pos.x, top), b(pos.x + w, top + h);
    float tm = fmaxf(0.0f, fminf(1.0f, t));
    if (tm > 0.02f) { // ON: lerp track + highlight
        ImVec4 tr(0.478f + (1.0f-0.478f)*tm, 0.302f + (0.42f-0.302f)*tm,
                  1.0f   + (0.62f-1.0f)*tm, 0.95f);
        dl->AddRectFilled(a, b, ImGui::GetColorU32(tr), h*0.5f);
        dl->AddLine(a + ImVec2(7,1.2f), b - ImVec2(7,1.2f), IM_COL32(255,255,255,26), 1.0f);
    } else {
        dl->AddRectFilled(a, b, IM_COL32(30,24,48,242), h*0.5f);
        dl->AddRect(a, b, IM_COL32(140,92,255, hov?115:70), h*0.5f, 0, 1.0f);
    }
    float kx = pos.x + h*0.5f + tc * (w - h);
    if (*v) dl->AddCircleFilled(ImVec2(kx, top+h*0.5f), 12.5f,
        IM_COL32(255,107,158, (int)((0.16f+0.04f*sinf((float)ImGui::GetTime()*9.4f))*255)), 20);
    dl->AddCircleFilled(ImVec2(kx, top+h*0.5f+0.9f), 8.5f, IM_COL32(0,0,0,70), 20);
    dl->AddCircleFilled(ImVec2(kx, top+h*0.5f), 8.5f, IM_COL32(255,255,255,245), 20);
    if (tm > 0.85f) // heart fades into knob at the end of the throw
        sb_draw_heart2(dl, ImVec2(kx, top+h*0.5f), 3.0f,
                       IM_COL32(255,107,158,(int)(255*(tm-0.85f)/0.15f)), 0.0f, 0.0f);

    ImVec4 tc2(SB_DIM.x + (0.97f-SB_DIM.x)*tm, SB_DIM.y + (0.95f-SB_DIM.y)*tm,
               SB_DIM.z + (1.0f-SB_DIM.z)*tm, 1.0f);
    if (hov) { tc2.x = fminf(1,tc2.x+0.1f); tc2.y = fminf(1,tc2.y+0.1f); tc2.z = fminf(1,tc2.z+0.1f); }
    dl->AddText(ImVec2(pos.x + w + gap, pos.y + (row_h - lsz.y)*0.5f),
                ImGui::GetColorU32(tc2), label);
    return clicked;
}
```

Call sites: `static SbSwState an_drone, an_esp, ...` instead of `float an_*`.

### 4.3 Slider `sb_slider` — hairline track, gradient fill, glowing grab

Layout: `[label 10.5pt SB_DIM]  [track 130pt]  [value 11pt SB_GOLD]`. Track 4 px tall,
rounding 2, bg `#1E1830`@0.9 + border `#8C5CFF`@0.25. Fill = lerp(`#FF6B9E`,`#FFD373`,
fraction) rounded rect 4 px. Grab: 14 px white circle + 1.5 px rose ring + glow
`#FF6B9E`@0.30 r=11 (0.5 while dragging, ring brightens). Drag via InvisibleButton over
the track: `t = clamp01((io.MousePos.x - x0)/width)`.

```cpp
static bool sb_slider(const char *id, float *v, float lo, float hi,
                      const char *fmt, float width = 130.0f, const char *label = nullptr) {
    ImGuiIO &io = ImGui::GetIO();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 row = ImGui::GetCursorScreenPos();
    if (label) {
        if (g_font_text) ImGui::PushFont(g_font_text, 10.5f);
        ImGui::TextColored(SB_DIM, "%s", label);
        if (g_font_text) ImGui::PopFont();
        ImGui::SameLine(0, 8);
        row = ImGui::GetCursorScreenPos();
    }
    float fr = (*v - lo) / (hi - lo);
    ImGui::InvisibleButton(id, ImVec2(width, 20));
    bool act = ImGui::IsItemActive(), hov = ImGui::IsItemHovered();
    bool ch = false;
    if (act) {
        float nt = fmaxf(0.0f, fminf(1.0f, (io.MousePos.x - row.x) / width));
        float nv = lo + (hi - lo) * nt;
        if (nv != *v) { *v = nv; ch = true; }
    }
    ImVec2 p0(row.x, row.y + 8.0f), p1(row.x + width, row.y + 12.0f);
    dl->AddRectFilled(p0, p1, IM_COL32(30,24,48,230), 2.0f);
    dl->AddRect(p0, p1, IM_COL32(140,92,255, hov||act?90:55), 2.0f, 0, 1.0f);
    float fx = row.x + width * fr;
    if (fr > 0.01f) {
        ImVec4 fc(1.0f, 0.42f + (0.83f-0.42f)*fr, 0.62f + (0.45f-0.62f)*fr, 0.95f); // rose->gold
        dl->AddRectFilled(ImVec2(p0.x, p0.y), ImVec2(fx, p1.y), ImGui::GetColorU32(fc), 2.0f);
    }
    float gy = row.y + 10.0f;
    dl->AddCircleFilled(ImVec2(fx, gy), act?11.5f:10.0f, IM_COL32(255,107,158, act?128:76), 20);
    dl->AddCircleFilled(ImVec2(fx, gy), 7.0f, IM_COL32(255,255,255,245), 20);
    dl->AddCircle(ImVec2(fx, gy), 7.0f, IM_COL32(255,107,158,220), 20, 1.5f);
    // value text
    char buf[32]; snprintf(buf, sizeof buf, fmt, *v);
    ImVec2 vsz = ImGui::CalcTextSize(buf);
    dl->AddText(ImVec2(row.x + width + 10, gy - vsz.y*0.5f),
                ImGui::GetColorU32(SB_GOLD), buf);
    ImGui::Dummy(ImVec2(width + 10 + vsz.x, 20));
    return ch || act; // caller stores to atomic
}
```

FOV row becomes: `sb_slider("##sb_fov", &fov, 20, 100, "%.0f", 130, "distance")`.

### 4.4 Color pickers → swatches `sb_color`

Replace both `ColorEdit4` rows with 20×20 swatches (rounding 6) filled with the color,
1 px border `#FFFFFF`@0.18 (hover 0.45) + label 12 pt SB_TEXT to the right at x+27.
Click → `OpenPopup` on the swatch; popup (bg `#140F22`@0.98, rounding 10) contains a
`ColorEdit3` (NoAlpha) plus two micro sliders (Hue 0-360 / Light) if desired. Keeps
current g_esp_col_box / g_esp_col_corner targets unchanged.

### 4.5 Collapsible header `sb_section_head`

Row 22 pt: animated chevron (2 AddLines, vertex lerps from ">" closed to "v" open over
140 ms) + label 13 pt (SB_DIM idle, SB_GOLD hover, SB_TEXT open). Content indented 16 pt.

```cpp
// chevron: vertex V = (p.x+7, p.y+11); arms lerp by anim a (0..1, existing damper)
#define LERP(a_, b_, t_) ((a_) + ((b_) - (a_)) * (t_))
ImVec2 Va = V + ImVec2(LERP( 5.0f, -4.0f, a), LERP(-3.5f, 4.5f, a)); // ">" -> "\"
ImVec2 Vb = V + ImVec2(LERP( 5.0f,  4.0f, a), LERP( 3.5f, 4.5f, a)); // ">" -> "/"
#undef LERP
dl->AddLine(V, Va, col, 1.6f); dl->AddLine(V, Vb, col, 1.6f);
```
(closed arms point right, open arms point down; `col` = SB_DIM idle / SB_GOLD hover /
SB_TEXT open; `a` advanced like the current hover dampers: `a += (target-a)*min(1,dt*14)`.)

### 4.6 Buttons (Hide / Refresh)

Ghost style via style block: `Button #1E1830`@0.85, `ButtonHovered`
(0.243,0.129,0.239,0.95) = violet+rose tint, `ButtonActive` (0.322,0.165,0.302,1).
FrameRounding 9 at ~21 pt height reads as a soft pill. Hide label 11 pt SB_DIM → SB_TEXT
on hover. No exotic glyphs (no ✕/★ — LiberationSans subset may lack them; draw icons with
AddLine if ever needed).

---

## 5. Motion

Existing easings kept; add quint/in-back/spring. All dampers use `dt` clamped to 50 ms.

| # | Event | Duration | Curve | Detail |
|---|---|---|---|---|
| 1 | Window open | 300 ms | ease-out-quint | scale 0.94→1 **and** alpha 0→1 (animate W/H around center, not just Alpha) |
| 2 | Window close | 200 ms | ease-in-cubic | scale 1→0.94, alpha→0; on finish set `g_show=false` |
| 3 | Tab pill slide | 320 ms | ease-out-back (c1=1.70158) | slight overshoot past target slot |
| 4 | Tab content swap | 260 ms | ease-out-quint | slide 14 px→0, alpha 0.2→1 (keep current mechanism, retune) |
| 5 | Hover in/out | 120 ms | damper `dt*18` | color/border only |
| 6 | Toggle knob | spring | k=280, c=24 | ~5% overshoot, settles <350 ms |
| 7 | Heart pulse | 1.57 s loop | sin | scale ±6%; halo breathes ±15% at 3.14 s (half rate) |
| 8 | Shimmer pass | 4.5 s loop | linear | 56 px highlight, ~1.2 s gap between passes |
| 9 | Aurora drift | 45–90 s loops | sin/cos | alpha ±30%, positions ±0.1·ws |
| 10 | Star twinkle | 1–3 s per star | sin, random phase | alpha 0.06→0.20 |

```cpp
static float sb_ease_out_quint(float t){ float u=1-t; return 1-u*u*u*u*u; }
static float sb_ease_in_cubic(float t) { return t*t*t; }
static float sb_ease_out_back(float t) { const float c1=1.70158f,c3=c1+1,u=t-1;
                                        return 1+c3*u*u*u+c1*u*u; }
```

**Open:** replace `g_open_t += dt*5.5` with `g_open_t = min(1, g_open_t + dt/0.30)`,
`open_e = sb_ease_out_quint(g_open_t)`; window size
`W' = W*(0.94+0.06*open_e)`, `H' = H*(0.94+0.06*open_e)` recomputed each frame before
`SetNextWindowSize` (center pos already computed from W/H).

**Pill:** `g_pill_slot = lerp(prev_slot, target, sb_ease_out_back(min(1, g_tab_t/0.32)))`
where `g_tab_t` advances `dt/0.32` — replaces the exponential damper `dt*18`.

**Close (needs 2-line gate change in `sb_maybe_render`, flag in scope of in-flight work):**
add `static std::atomic<bool> g_ui_closing(false)`. Hide button / dismiss gesture set it
instead of clearing `g_show` directly; render gate becomes
`if (g_show.load() || g_ui_closing.load()) sb_draw_ui();`. Inside `sb_draw_ui`, when
closing, drive `close_t += dt/0.20`, `e = sb_ease_in_cubic(close_t)`, scale
`1-0.06*e`, alpha `1-e`; when `close_t>=1` → `g_show=false; g_ui_closing=false;`.

---

## 6. Heart & branding

`sb_draw_heart2` — same geometry (2 circles + triangle, no new assets), three upgrades:
breathing halo, sheen core, specular dot. Plus an **orbiting star** for the celestial bit.

```cpp
static void sb_draw_heart2(ImDrawList *dl, ImVec2 c, float s, ImU32 col,
                           float glow_a, float t) {
    if (glow_a > 0.001f) { // breathing halo (glow_a already includes the breath)
        dl->AddCircleFilled(c, s*2.1f, IM_COL32(255,107,158,(int)(glow_a*0.35f*255)), 24);
        dl->AddCircleFilled(c, s*1.45f, IM_COL32(255,107,158,(int)(glow_a*255)), 24);
    }
    float r = s * 0.52f;
    dl->AddCircleFilled(ImVec2(c.x - s*0.45f, c.y - s*0.25f), r, col, 20);
    dl->AddCircleFilled(ImVec2(c.x + s*0.45f, c.y - s*0.25f), r, col, 20);
    dl->AddTriangleFilled(ImVec2(c.x - s*0.95f, c.y - s*0.05f),
                          ImVec2(c.x + s*0.95f, c.y - s*0.05f),
                          ImVec2(c.x, c.y + s), col);
    dl->AddCircleFilled(ImVec2(c.x - s*0.18f, c.y - s*0.30f), s*0.30f, // sheen
                        IM_COL32(255,235,245,110), 12);
    dl->AddCircleFilled(ImVec2(c.x - s*0.42f, c.y - s*0.42f), s*0.13f, // specular
                        IM_COL32(255,255,255,200), 8);
}

static void sb_orbit_star(ImDrawList *dl, ImVec2 c, float s, float t, float speed = 1.1f) {
    float a = t * speed, rr = s * 1.9f;
    ImVec2 p(c.x + cosf(a)*rr, c.y + sinf(a)*rr*0.6f); // elliptical orbit
    float tw = 0.55f + 0.45f*sinf(t*3.0f + a*2.0f);
    ImU32 col = IM_COL32(255,240,250,(int)(tw*220));
    dl->AddLine(p - ImVec2(2.6f,0), p + ImVec2(2.6f,0), col, 1.0f);
    dl->AddLine(p - ImVec2(0,2.6f), p + ImVec2(0,2.6f), col, 1.0f);
    dl->AddCircleFilled(p, 1.0f, IM_COL32(255,255,255,(int)(tw*255)), 6);
}
```

Usage: header heart s=6 (`glow_a = 0.5+0.5*sin(t*2.0)` breath, orbit star around it);
sidebar/knob hearts s=3–4.4 without orbit (keep them calm); Skins page hero heart keeps
its big pulse but gets `sb_draw_heart2` + orbit star. Brand lockup: heart, then
`celestia` SB_GOLD 15 pt, `.fun` SB_ROSE 15 pt (SameLine 0,1), version chip right.

---

## 7. Standout details («wow»)

### 7.1 Nebula window — aurora + starfield + edge bloom

Three huge soft blobs drifting at different slow frequencies (replaces the current two
spots), 12 twinkling stars, and a rose bloom just outside the window edge drawn on the
**foreground** draw list after `End()` (nested rounded rects, §1 G5).

```cpp
// right after Begin(), before any widget:
wdl->PushClipRect(wp, ImVec2(wp.x + ws.x, wp.y + ws.y));
auto blob = [&](ImVec2 p, float r, ImU32 col) { wdl->AddCircleFilled(p, r, col, 32); };
blob(ImVec2(wp.x + ws.x*(0.22f + 0.10f*sinf(t*0.11f)), wp.y + ws.y*1.05f),
     ws.x*0.75f, IM_COL32(140, 92,255,(int)((0.055f+0.020f*sinf(t*0.23f))*255*open_e)));
blob(ImVec2(wp.x + ws.x*(0.92f + 0.06f*cosf(t*0.09f)), wp.y + ws.y*(0.05f+0.04f*sinf(t*0.13f))),
     ws.x*0.60f, IM_COL32(255,107,158,(int)((0.050f+0.018f*cosf(t*0.17f))*255*open_e)));
blob(ImVec2(wp.x + ws.x*(0.60f + 0.12f*sinf(t*0.07f+2.0f)), wp.y + ws.y*0.55f),
     ws.x*0.55f, IM_COL32(115,242,199,(int)((0.028f+0.012f*sinf(t*0.19f+1.0f))*255*open_e)));
// starfield: deterministic pseudo-random per index
for (int i = 0; i < 12; i++) {
    float rx = sinf(i*12.9898f)*43758.5453f; rx = rx - floorf(rx);
    float ry = sinf(i*78.2330f)*12543.1230f; ry = ry - floorf(ry);
    float sa = 0.06f + 0.14f*(0.5f+0.5f*sinf(t*(0.6f+rx*0.9f) + rx*6.283f));
    wdl->AddCircleFilled(ImVec2(wp.x+8+rx*(ws.x-16), wp.y+8+ry*(ws.y-16)),
                         1.0f, IM_COL32(255,255,255,(int)(sa*255*open_e)), 6);
}
wdl->PopClipRect();
// after End(): edge bloom on foreground DL
ImGui::GetForegroundDrawList()->AddRect(wp - ImVec2(2,2), wp + ws + ImVec2(2,2),
    IM_COL32(255,107,158,13), 18.0f, 0, 1.5f); // x3 nested, alpha 13/8/5, +2/+4/+6 px
```

If stars read noisy over text, restrict them to the header strip + sidebar column.

### 7.2 Shimmer hairlines

The two `ImGui::Separator()` calls (under header, above status) become 1 px hairlines
`#8C5CFF`@0.18 with a 56 px rose highlight sweeping across every ~4.5 s:

```cpp
static void sb_shimmer(ImDrawList *dl, float x0, float x1, float y, float t) {
    dl->AddLine(ImVec2(x0,y), ImVec2(x1,y), IM_COL32(140,92,255,46), 1.0f);
    float len = x1 - x0, hl = 56.0f;
    float cyc = fmodf(t / 4.5f, 1.0f);              // 4.5 s period incl. gap
    if (cyc > 0.75f) return;                        // 25% rest between passes
    float x = x0 - hl + (cyc / 0.75f) * (len + 2*hl);
    const int N = 10;
    for (int i = 0; i < N; i++) {                   // fade in/out via sin ramp
        float f = i / (float)(N - 1);
        float a = sinf(f * 3.14159f) * 80.0f;
        float sx = x + f * hl;
        dl->AddLine(ImVec2(sx, y), ImVec2(sx + hl/N + 1.0f, y),
                    IM_COL32(255,107,158,(int)a), 1.0f);
    }
}
```

### 7.3 Living heart + micro-delights

The heart is never static: halo breathes at half the pulse rate, the orbit star circles
it (header + Skins page only), and the **toggle knob grows a tiny heart** when switched
ON (§4.2). Active toggle halos pulse at 1.5 Hz. These three cues tie "celestial" (orbit,
stars) and "love" (heart) into one language without a single new asset.

---

## 8. Global style diff (sb_init_imgui)

Replace the current style block values with:

```cpp
ImGuiStyle &st = ImGui::GetStyle();
st.WindowRounding = 16; st.WindowBorderSize = 1;
st.ChildRounding = 0;   st.ChildBorderSize = 0;
st.FrameRounding = 9;   st.GrabRounding = 9;
st.PopupRounding = 10;  st.ScrollbarRounding = 3; st.ScrollbarSize = 6;
st.WindowPadding = ImVec2(0,0);
st.FramePadding = ImVec2(10,5);
st.ItemSpacing = ImVec2(8,6);
st.ItemInnerSpacing = ImVec2(6,5);
st.IndentSpacing = 16;
ImVec4 *c = st.Colors;
c[ImGuiCol_Text]                 = ImVec4(0.949f,0.933f,0.980f,1.00f); // F2EEFA
c[ImGuiCol_TextDisabled]         = ImVec4(0.431f,0.400f,0.522f,1.00f); // 6E6685
c[ImGuiCol_WindowBg]             = ImVec4(0.043f,0.031f,0.090f,0.965f);// 0B0817
c[ImGuiCol_ChildBg]              = ImVec4(0.000f,0.000f,0.000f,0.000f);
c[ImGuiCol_PopupBg]              = ImVec4(0.078f,0.059f,0.137f,0.980f);
c[ImGuiCol_Border]               = ImVec4(0.549f,0.361f,1.000f,0.400f);// 8C5CFF
c[ImGuiCol_TitleBgActive]        = ImVec4(0.106f,0.063f,0.204f,1.000f);// only if titlebar kept
c[ImGuiCol_FrameBg]              = ImVec4(0.118f,0.094f,0.188f,0.900f);// 1E1830
c[ImGuiCol_FrameBgHovered]       = ImVec4(0.161f,0.129f,0.251f,0.950f);
c[ImGuiCol_FrameBgActive]        = ImVec4(0.212f,0.165f,0.322f,1.000f);
c[ImGuiCol_Button]               = ImVec4(0.118f,0.094f,0.188f,0.850f);
c[ImGuiCol_ButtonHovered]        = ImVec4(0.243f,0.129f,0.239f,0.950f);
c[ImGuiCol_ButtonActive]         = ImVec4(0.322f,0.165f,0.302f,1.000f);
c[ImGuiCol_CheckMark]            = SB_ROSE;
c[ImGuiCol_SliderGrab]           = SB_ROSE;
c[ImGuiCol_SliderGrabActive]     = ImVec4(1.00f,0.62f,0.76f,1.00f);
c[ImGuiCol_Separator]            = ImVec4(0.549f,0.361f,1.000f,0.250f);
c[ImGuiCol_ScrollbarBg]          = ImVec4(0.043f,0.031f,0.090f,0.600f);
c[ImGuiCol_ScrollbarGrab]        = ImVec4(0.549f,0.361f,1.000f,0.450f);
c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(1.00f,0.42f,0.62f,0.60f);
c[ImGuiCol_ScrollbarGrabActive]  = ImVec4(1.00f,0.42f,0.62f,0.80f);
```

(Header/Button/Slider colors above are for the fallback titlebar path and any stock
widgets; the custom components draw their own colors.)

---

## 9. Implementation checklist

New helpers (all static, in the menu section of celestia.mm):
`sb_ease_out_quint`, `sb_ease_in_cubic`, `sb_ease_out_back`, `sb_draw_heart2`,
`sb_orbit_star`, `sb_shimmer`, `sb_section`, `sb_toggle2` (+`SbSwState`), `sb_slider`,
`sb_color`, `sb_section_head` (collapsible), nebula block inside `sb_draw_ui`.

Touched functions: `sb_init_imgui` (style block §8), `sb_draw_ui` (header/layout/status/
close anim/pill motion), `sb_page_visual` (new toggle/slider/collapsible/swatch),
`sb_page_skins` (heart2 + orbit), `sb_page_files`/`sb_page_debug` (section headers,
ghost buttons). **Not touched:** sb_esp.inc, sb_srv.inc (per task constraints).

Gotchas:
- Draw order: window-DL decorations go right after `Begin()`; child windows (sidebar,
  body) render **over** them — that's intended (aurora shows in content area, sidebar
  gets its own flat panel tint).
- `PushClipRect`/`PopClipRect` around nebula so blobs never spill outside the window.
- Edge bloom uses `ImGui::GetForegroundDrawList()` **after** `End()` (draws over game too —
  that's the point; alpha ≤ 13/255).
- Keep all `##sb_*` IDs and atomic names identical so in-flight work and settings survive.
- No exotic glyphs (✕ ★ ▾ may be missing from the font subset) — icons via AddLine only.
- Touch targets ≥ 26 pt everywhere (tabs 26, toggle rows 30, sliders 20 track + 8 pad).
- Perf: ~40 extra primitive calls/frame at 30 Hz ticker — negligible.
- `SB_DIM` value changes (#9489AD → #A79FBD): grep for other users before shipping;
  `SB_GOLD`/`SB_ROSE` values stay identical.

Suggested landing order: §8 styles → §4.2 toggle → §5 open/close+pill → §4.3 slider →
§7.1 nebula → §7.2 shimmer → §6 heart → §4.5/4.4 collapsible+swatch.