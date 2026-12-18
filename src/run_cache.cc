#include "imgui_accesskit/run_cache.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#ifndef IMGUI_ACCESSKIT_NO_OPENGL
#include <SDL3/SDL_opengl.h>
#endif
#include <pango/pangocairo.h>

#ifndef IMGUI_ACCESSKIT_NO_OPENGL
#ifndef GL_TEXTURE_SWIZZLE_RGBA
#define GL_TEXTURE_SWIZZLE_RGBA 0x8E46
#endif
#ifndef GL_R8
#define GL_R8 0x8229
#endif
#ifndef GL_RED
#define GL_RED 0x1903
#endif
#ifndef GL_UNPACK_ROW_LENGTH
#define GL_UNPACK_ROW_LENGTH 0x0CF2
#endif
#endif

namespace imgui_accesskit::text {
namespace {

double ms_since(std::chrono::steady_clock::time_point t0) {
  return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

inline int32_t quantize(float v, double mult) {
  const double scaled = double(v) * mult;
  if (!(scaled > -2147483000.0 && scaled < 2147483000.0)) {
    if (scaled <= -2147483000.0) return -2147483000;
    if (scaled >= 2147483000.0) return 2147483000;
    return 0;  // NaN
  }
  return static_cast<int32_t>(scaled >= 0.0 ? scaled + 0.5 : scaled - 0.5);
}

struct StyleKey {
  int32_t size_q = 0;       // round(size * 100)
  int32_t max_width_q = 0;  // round(max_width * 10)
  int32_t fit_slot_q = 0;   // round(fit_slot * 100)
  int32_t scale_q = 0;      // round(scale * 1000)
  int32_t weight = 0;
  uint8_t flags = 0;        // bit 0: monospace, bit 1: wrap, bits 2-3: dir, bits 4-5: align
  bool operator==(const StyleKey&) const = default;
};

StyleKey make_style_key(const RunStyle& s, bool force_unwrapped = false) {
  StyleKey k;
  k.size_q = quantize(s.size, 100.0);
  k.max_width_q = force_unwrapped ? -10 : quantize(s.max_width, 10.0);
  k.fit_slot_q = quantize(s.fit_slot, 100.0);
  k.scale_q = quantize(s.scale, 1000.0);
  k.weight = static_cast<int32_t>(s.weight);
  const bool wrap = force_unwrapped ? false : s.wrap;
  k.flags = static_cast<uint8_t>((s.monospace ? 1u : 0u) | (wrap ? 2u : 0u) |
                                 ((static_cast<uint8_t>(s.dir) & 3u) << 2) |
                                 ((static_cast<uint8_t>(s.align) & 3u) << 4));
  return k;
}

inline uint64_t mix64(uint64_t x) {
  x ^= x >> 30;
  x *= 0xbf58476d1ce4e5b9ULL;
  x ^= x >> 27;
  x *= 0x94d049bb133111ebULL;
  x ^= x >> 31;
  return x;
}

inline uint64_t hash_bytes(uint64_t h, std::string_view sv) {
  const char* data = sv.data();
  const size_t len = sv.size();
  size_t i = 0;
  for (; i + 8 <= len; i += 8) {
    uint64_t v = 0;
    std::memcpy(&v, data + i, 8);
    h = (h ^ v) * 0x9e3779b185ebca87ULL;
    h ^= h >> 33;
  }
  if (i < len) {
    uint64_t v = 0;
    std::memcpy(&v, data + i, len - i);
    h = (h ^ v) * 0x9e3779b185ebca87ULL;
  }
  return mix64(h ^ len);
}

inline uint64_t hash_run_key(const StyleKey& sk, std::string_view family, std::string_view text) {
  const uint64_t a = (static_cast<uint64_t>(static_cast<uint32_t>(sk.size_q)) << 32) |
                     static_cast<uint32_t>(sk.max_width_q);
  const uint64_t b = (static_cast<uint64_t>(static_cast<uint32_t>(sk.fit_slot_q)) << 32) |
                     static_cast<uint32_t>(sk.scale_q);
  const uint64_t c = (static_cast<uint64_t>(static_cast<uint32_t>(sk.weight)) << 8) | sk.flags;
  uint64_t h = mix64(a ^ 0x243f6a8885a308d3ULL);
  h = mix64(h ^ b);
  h = mix64(h ^ c);
  if (!family.empty()) h = hash_bytes(h ^ 0x13198a2e03707344ULL, family);
  h = hash_bytes(h ^ 0xa4093822299f31d0ULL, text);
  return h != 0 ? h : 1;
}

struct MetricsKey {
  int32_t size_q = 0;
  int32_t scale_q = 0;
  int32_t weight = 0;
  bool effective_mono = false;
  bool operator==(const MetricsKey&) const = default;
};

inline uint64_t hash_metrics_key(const MetricsKey& mk, std::string_view family) {
  const uint64_t a = (static_cast<uint64_t>(static_cast<uint32_t>(mk.size_q)) << 32) |
                     static_cast<uint32_t>(mk.scale_q);
  const uint64_t b = (static_cast<uint64_t>(static_cast<uint32_t>(mk.weight)) << 1) | (mk.effective_mono ? 1u : 0u);
  uint64_t h = mix64(a ^ 0x082efa98ec4e6c89ULL);
  h = mix64(h ^ b);
  if (!family.empty()) h = hash_bytes(h ^ 0x452821e638d01377ULL, family);
  return h != 0 ? h : 1;
}

struct FontDescKey {
  int32_t abs_size_q = 0;  // round(size * size_factor * scale * 100)
  int32_t weight = 0;
  bool effective_mono = false;
  bool operator==(const FontDescKey&) const = default;
};

inline uint64_t hash_font_desc_key(const FontDescKey& fk, std::string_view family) {
  const uint64_t a = (static_cast<uint64_t>(static_cast<uint32_t>(fk.abs_size_q)) << 32) |
                     static_cast<uint32_t>(fk.weight);
  uint64_t h = mix64(a ^ (fk.effective_mono ? 0xbe5466cf34e90c6cULL : 0xc0ac29b7c97c50ddULL));
  if (!family.empty()) h = hash_bytes(h ^ 0x3f84d5b5b5470917ULL, family);
  return h != 0 ? h : 1;
}

PangoFontDescription* create_font_desc(const RunStyle& s, float size_factor) {
  PangoFontDescription* d = pango_font_description_new();
  pango_font_description_set_family(d, s.family.empty() ? (s.monospace ? "Noto Sans Mono" : "Noto Sans")
                                                        : s.family.c_str());
  pango_font_description_set_weight(d, static_cast<PangoWeight>(s.weight));
  // Absolute sizes are device pixels and ignore the context resolution, so size × scale.
  pango_font_description_set_absolute_size(d, double(s.size * size_factor * s.scale) * PANGO_SCALE);
  return d;
}

// The context state a layout of this style is shaped with (shared by every layout of the context).
void set_context_for(PangoContext* context, const RunStyle& style) {
  const PangoDirection dir = style.dir == Dir::kRtl   ? PANGO_DIRECTION_RTL
                             : style.dir == Dir::kLtr ? PANGO_DIRECTION_LTR
                                                      : PANGO_DIRECTION_WEAK_LTR;
  if (pango_context_get_base_dir(context) != dir) pango_context_set_base_dir(context, dir);
}

constexpr size_t kHitLayouts = 48;  // ≥ the body blocks visible at once, so a selection never thrashes
constexpr size_t kMaxFontDescs = 256;
constexpr size_t kMaxScratchBytes = size_t{1} << 20;

// Codepoints that may be drawn from a colour font: pictographs, dingbats/misc symbols, regional
// indicators, keycap and emoji presentation selectors.
bool may_need_color(std::string_view text) {
  const char* p = text.data();
  const char* const end = p + text.size();
  while (p < end) {
    if (static_cast<unsigned char>(*p) < 0x80) {
      ++p;
      continue;
    }
    const gunichar c = g_utf8_get_char_validated(p, static_cast<gssize>(end - p));
    if (c == gunichar(-1) || c == gunichar(-2)) return false;
    if (c >= 0x1F000 || (c >= 0x2600 && c <= 0x27BF) || c == 0xFE0F || c == 0x20E3 || (c >= 0x2B00 && c <= 0x2BFF))
      return true;
    p = g_utf8_next_char(p);
  }
  return false;
}

}  // namespace

struct RunCache::Impl {
  struct Entry {
    TextRun run;
    StyleKey style;
    std::string family;
    std::string text;
    uint64_t hash = 0;
    uint64_t frame = 0;
    Entry* prev = nullptr;
    Entry* next = nullptr;
  };

  struct RunSlot {
    uint64_t hash = 0;
    Entry* entry = nullptr;
  };

  struct WidthSlot {
    uint64_t hash = 0;
    StyleKey style;
    std::string family;
    std::string text;
    float width = 0;
  };

  struct MetricsSlot {
    uint64_t hash = 0;
    MetricsKey key;
    std::string family;
    Metrics value;
  };

  struct FontDescSlot {
    uint64_t hash = 0;
    FontDescKey key;
    std::string family;
    PangoFontDescription* desc = nullptr;
  };

  struct HitEntry {
    StyleKey style;
    std::string family;
    std::string text;
    uint64_t hash = 0;
    PangoLayout* layout = nullptr;
    int dx = 0, dy = 0;  // where the run's raster puts the layout origin (physical px)
    HitEntry* prev = nullptr;
    HitEntry* next = nullptr;
  };

  std::vector<RunSlot> run_slots;
  size_t run_count = 0;
  Entry* lru_head = nullptr;
  Entry* lru_tail = nullptr;

  std::vector<WidthSlot> width_slots;
  size_t width_count = 0;

  std::vector<MetricsSlot> metrics_slots;
  size_t metrics_count = 0;

  std::vector<FontDescSlot> font_slots;
  size_t font_count = 0;

  HitEntry* hits_head = nullptr;
  HitEntry* hits_tail = nullptr;
  size_t hits_count = 0;

  std::vector<unsigned char> scratch_a8;

  ~Impl() {
    clear_font_descs();
    // Runs and hits are cleaned up by RunCache::clear() before Impl is destroyed.
  }

  void clear_font_descs() {
    for (FontDescSlot& s : font_slots) {
      if (s.desc != nullptr) pango_font_description_free(s.desc);
    }
    font_slots.clear();
    font_count = 0;
  }

  // ---- Run table (open-addressed, backward-shift deletion, pointer-stable Entry*) ----
  Entry* find_run(uint64_t h, const StyleKey& sk, std::string_view family, std::string_view text) const {
    if (run_slots.empty()) return nullptr;
    const size_t mask = run_slots.size() - 1;
    for (size_t idx = h & mask;; idx = (idx + 1) & mask) {
      const RunSlot& s = run_slots[idx];
      if (s.entry == nullptr) return nullptr;
      if (s.hash == h) {
        Entry* e = s.entry;
        if (e->style == sk && e->text == text && e->family == family) return e;
      }
    }
  }

  void rehash_runs(size_t new_cap) {
    std::vector<RunSlot> next(new_cap);
    const size_t mask = new_cap - 1;
    for (const RunSlot& s : run_slots) {
      if (s.entry == nullptr) continue;
      size_t idx = s.hash & mask;
      while (next[idx].entry != nullptr) idx = (idx + 1) & mask;
      next[idx] = s;
    }
    run_slots.swap(next);
  }

  void insert_run_slot(uint64_t h, Entry* e) {
    if (run_slots.empty()) {
      rehash_runs(64);
    } else if ((run_count + 1) * 10 >= run_slots.size() * 6) {
      rehash_runs(run_slots.size() * 2);
    }
    const size_t mask = run_slots.size() - 1;
    size_t idx = h & mask;
    while (run_slots[idx].entry != nullptr) idx = (idx + 1) & mask;
    run_slots[idx] = {h, e};
    ++run_count;
  }

  void erase_run_slot(uint64_t h, Entry* e) {
    if (run_slots.empty()) return;
    const size_t mask = run_slots.size() - 1;
    size_t idx = h & mask;
    while (run_slots[idx].entry != nullptr) {
      if (run_slots[idx].entry == e) {
        size_t hole = idx;
        for (size_t cur = (hole + 1) & mask; run_slots[cur].entry != nullptr; cur = (cur + 1) & mask) {
          const size_t ideal = run_slots[cur].hash & mask;
          if (((hole - ideal) & mask) < ((cur - ideal) & mask)) {
            run_slots[hole] = run_slots[cur];
            hole = cur;
          }
        }
        run_slots[hole] = {};
        --run_count;
        return;
      }
      idx = (idx + 1) & mask;
    }
  }

  void lru_push_front(Entry* e) {
    e->prev = nullptr;
    e->next = lru_head;
    if (lru_head != nullptr) lru_head->prev = e;
    else lru_tail = e;
    lru_head = e;
  }

  void lru_unlink(Entry* e) {
    if (e->prev != nullptr) e->prev->next = e->next;
    else lru_head = e->next;
    if (e->next != nullptr) e->next->prev = e->prev;
    else lru_tail = e->prev;
    e->prev = e->next = nullptr;
  }

  void lru_touch(Entry* e, uint64_t frame) {
    if (e != lru_head) {
      lru_unlink(e);
      lru_push_front(e);
    }
    e->frame = frame;
  }

  // ---- Width cache (open-addressed flat table) ----
  const float* find_width(uint64_t h, const StyleKey& sk, std::string_view family, std::string_view text) const {
    if (width_slots.empty()) return nullptr;
    const size_t mask = width_slots.size() - 1;
    for (size_t idx = h & mask;; idx = (idx + 1) & mask) {
      const WidthSlot& s = width_slots[idx];
      if (s.hash == 0) return nullptr;
      if (s.hash == h && s.style == sk && s.text == text && s.family == family) return &s.width;
    }
  }

  void rehash_widths(size_t new_cap) {
    std::vector<WidthSlot> next(new_cap);
    const size_t mask = new_cap - 1;
    for (WidthSlot& s : width_slots) {
      if (s.hash == 0) continue;
      size_t idx = s.hash & mask;
      while (next[idx].hash != 0) idx = (idx + 1) & mask;
      next[idx] = std::move(s);
    }
    width_slots.swap(next);
  }

  void insert_width(uint64_t h, const StyleKey& sk, std::string_view family, std::string_view text, float width) {
    if (width_count >= 16384) {
      width_slots.clear();
      width_count = 0;
    }
    if (width_slots.empty()) {
      rehash_widths(64);
    } else if ((width_count + 1) * 10 >= width_slots.size() * 6) {
      rehash_widths(width_slots.size() * 2);
    }
    const size_t mask = width_slots.size() - 1;
    size_t idx = h & mask;
    while (width_slots[idx].hash != 0) idx = (idx + 1) & mask;
    WidthSlot& dst = width_slots[idx];
    dst.hash = h;
    dst.style = sk;
    dst.family.assign(family);
    dst.text.assign(text);
    dst.width = width;
    ++width_count;
  }

  // ---- Metrics cache (open-addressed flat table) ----
  const Metrics* find_metrics(uint64_t h, const MetricsKey& mk, std::string_view family) const {
    if (metrics_slots.empty()) return nullptr;
    const size_t mask = metrics_slots.size() - 1;
    for (size_t idx = h & mask;; idx = (idx + 1) & mask) {
      const MetricsSlot& s = metrics_slots[idx];
      if (s.hash == 0) return nullptr;
      if (s.hash == h && s.key == mk && s.family == family) return &s.value;
    }
  }

  void rehash_metrics(size_t new_cap) {
    std::vector<MetricsSlot> next(new_cap);
    const size_t mask = new_cap - 1;
    for (MetricsSlot& s : metrics_slots) {
      if (s.hash == 0) continue;
      size_t idx = s.hash & mask;
      while (next[idx].hash != 0) idx = (idx + 1) & mask;
      next[idx] = std::move(s);
    }
    metrics_slots.swap(next);
  }

  void insert_metrics(uint64_t h, const MetricsKey& mk, std::string_view family, Metrics m) {
    if (metrics_slots.empty()) {
      rehash_metrics(32);
    } else if ((metrics_count + 1) * 10 >= metrics_slots.size() * 6) {
      rehash_metrics(metrics_slots.size() * 2);
    }
    const size_t mask = metrics_slots.size() - 1;
    size_t idx = h & mask;
    while (metrics_slots[idx].hash != 0) idx = (idx + 1) & mask;
    MetricsSlot& dst = metrics_slots[idx];
    dst.hash = h;
    dst.key = mk;
    dst.family.assign(family);
    dst.value = m;
    ++metrics_count;
  }

  // ---- PangoFontDescription cache ----
  const PangoFontDescription* get_font_desc(const RunStyle& s, float size_factor) {
    FontDescKey fk;
    fk.abs_size_q = quantize(s.size * size_factor * s.scale, 100.0);
    fk.weight = static_cast<int32_t>(s.weight);
    fk.effective_mono = s.family.empty() && s.monospace;
    const uint64_t h = hash_font_desc_key(fk, s.family);
    if (!font_slots.empty()) {
      const size_t mask = font_slots.size() - 1;
      for (size_t idx = h & mask;; idx = (idx + 1) & mask) {
        const FontDescSlot& slot = font_slots[idx];
        if (slot.hash == 0) break;
        if (slot.hash == h && slot.key == fk && slot.family == s.family) return slot.desc;
      }
    }
    if (font_count >= kMaxFontDescs) clear_font_descs();
    if (font_slots.empty()) {
      font_slots.resize(32);
    } else if ((font_count + 1) * 10 >= font_slots.size() * 6) {
      std::vector<FontDescSlot> next(font_slots.size() * 2);
      const size_t mask = next.size() - 1;
      for (FontDescSlot& old : font_slots) {
        if (old.hash == 0) continue;
        size_t idx = old.hash & mask;
        while (next[idx].hash != 0) idx = (idx + 1) & mask;
        next[idx] = std::move(old);
      }
      font_slots.swap(next);
    }
    PangoFontDescription* desc = create_font_desc(s, size_factor);
    const size_t mask = font_slots.size() - 1;
    size_t idx = h & mask;
    while (font_slots[idx].hash != 0) idx = (idx + 1) & mask;
    FontDescSlot& dst = font_slots[idx];
    dst.hash = h;
    dst.key = fk;
    dst.family = s.family;
    dst.desc = desc;
    ++font_count;
    return desc;
  }

  // ---- HitLayout LRU (at most kHitLayouts = 48 entries) ----
  void hits_push_front(HitEntry* h) {
    h->prev = nullptr;
    h->next = hits_head;
    if (hits_head != nullptr) hits_head->prev = h;
    else hits_tail = h;
    hits_head = h;
  }

  void hits_unlink(HitEntry* h) {
    if (h->prev != nullptr) h->prev->next = h->next;
    else hits_head = h->next;
    if (h->next != nullptr) h->next->prev = h->prev;
    else hits_tail = h->prev;
    h->prev = h->next = nullptr;
  }

  HitEntry* find_hit(uint64_t hash, const StyleKey& sk, std::string_view family, std::string_view text) {
    for (HitEntry* h = hits_head; h != nullptr; h = h->next) {
      if (h->hash == hash && h->style == sk && h->text == text && h->family == family) {
        if (h != hits_head) {
          hits_unlink(h);
          hits_push_front(h);
        }
        return h;
      }
    }
    return nullptr;
  }

  PangoLayout* make_layout_impl(PangoContext* context, std::string_view text, const RunStyle& style,
                                bool force_unwrapped) {
    set_context_for(context, style);
    PangoLayout* layout = pango_layout_new(context);
    pango_layout_set_font_description(layout, get_font_desc(style, 1.0f));
    pango_layout_set_auto_dir(layout, style.dir == Dir::kAuto);
    if (style.align == Align::kEnd) pango_layout_set_alignment(layout, PANGO_ALIGN_RIGHT);
    if (!force_unwrapped && style.max_width > 0) {
      pango_layout_set_width(layout, static_cast<int>(style.max_width * style.scale) * PANGO_SCALE);
      if (style.wrap) {
        pango_layout_set_wrap(layout, PANGO_WRAP_WORD_CHAR);
      } else {
        pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
        pango_layout_set_single_paragraph_mode(layout, TRUE);
      }
    }
    pango_layout_set_text(layout, text.data() != nullptr ? text.data() : "", static_cast<int>(text.size()));
    return layout;
  }

  HitEntry& get_hit_layout(PangoContext* context, std::string_view text, const RunStyle& style) {
    const StyleKey sk = make_style_key(style);
    const uint64_t hash = hash_run_key(sk, style.family, text);
    if (HitEntry* found = find_hit(hash, sk, style.family, text)) {
      // Layouts re-shape when the shared context changed since; give it back this style's state.
      set_context_for(context, style);
      return *found;
    }
    while (hits_count >= kHitLayouts && hits_tail != nullptr) {
      HitEntry* old = hits_tail;
      hits_unlink(old);
      g_object_unref(old->layout);
      delete old;
      --hits_count;
    }
    auto* h = new HitEntry;
    h->style = sk;
    h->family = style.family;
    h->text.assign(text);
    h->hash = hash;
    h->layout = make_layout_impl(context, text, style, false);
    PangoRectangle logical;
    pango_layout_get_pixel_extents(h->layout, nullptr, &logical);
    const bool boxed = style.max_width > 0 && (style.wrap || style.align == Align::kEnd);
    h->dx = boxed ? 0 : -logical.x;  // as rasterize() moves the layout into its texture
    h->dy = -logical.y;
    hits_push_front(h);
    ++hits_count;
    return *h;
  }
};

std::string RunStyle::key() const {
  char buf[160];
  // Colour is not part of the key: runs are alpha masks tinted at draw time.
  std::snprintf(buf, sizeof buf, "|%.2f|%d|%d|%.1f|%d|%d|%d|%.2f|%.3f|", double(size), weight, int(monospace),
                double(max_width), int(wrap), int(dir), int(align), double(fit_slot), double(scale));
  return family + buf;
}

void TextRun::draw(ImDrawList* dl, ImVec2 pos, ImU32 color) const {
  if (!texture) return;
  const float x = std::floor(pos.x * scale + 0.5f) / scale;
  const float y = std::floor(pos.y * scale + 0.5f) / scale;
  const ImVec2 s = size();
  dl->AddImage(ImTextureRef(ImTextureID(texture)), ImVec2(x, y), ImVec2(x + s.x, y + s.y), ImVec2(0, 0), ImVec2(1, 1),
               color);
  if (color_texture)  // keeps the run's opacity (disabled text), not its colour
    dl->AddImage(ImTextureRef(ImTextureID(color_texture)), ImVec2(x, y), ImVec2(x + s.x, y + s.y), ImVec2(0, 0),
                 ImVec2(1, 1), (color & IM_COL32_A_MASK) | 0x00FFFFFFu);
}

TextureId upload_rgba_texture(const unsigned char* data, int width, int height) {
#ifdef IMGUI_ACCESSKIT_NO_OPENGL
  (void)data;
  (void)width;
  (void)height;
  return 0;
#else
  GLuint tex = 0;
  glGenTextures(1, &tex);
  if (!tex) return 0;
  glBindTexture(GL_TEXTURE_2D, tex);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, data);
  return static_cast<TextureId>(tex);
#endif
}

TextureId upload_alpha_texture(const unsigned char* data, int width, int height, int stride, TextureId reuse) {
#ifdef IMGUI_ACCESSKIT_NO_OPENGL
  (void)data;
  (void)width;
  (void)height;
  (void)stride;
  (void)reuse;
  return 0;
#else
  GLuint tex = static_cast<GLuint>(reuse);
  if (!tex) glGenTextures(1, &tex);
  if (!tex) return 0;
  glBindTexture(GL_TEXTURE_2D, tex);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  const GLint swizzle[4] = {GL_ONE, GL_ONE, GL_ONE, GL_RED};  // alpha mask; RGB comes from the tint
  glTexParameteriv(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_RGBA, swizzle);
  glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, stride);
  glTexImage2D(GL_TEXTURE_2D, 0, GL_R8, width, height, 0, GL_RED, GL_UNSIGNED_BYTE, data);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  return static_cast<TextureId>(tex);
#endif
}

void delete_texture(TextureId texture) {
#ifdef IMGUI_ACCESSKIT_NO_OPENGL
  (void)texture;
#else
  if (!texture) return;
  GLuint t = static_cast<GLuint>(texture);
  glDeleteTextures(1, &t);
#endif
}

RunCache::RunCache(TextureOps textures)
    : textures_(std::move(textures)),
      fontmap_(pango_cairo_font_map_new()),
      context_(pango_font_map_create_context(fontmap_)),
      impl_(std::make_unique<Impl>()) {
  cairo_font_options_t* options = cairo_font_options_create();
  cairo_font_options_set_antialias(options, CAIRO_ANTIALIAS_GRAY);  // no subpixel AA in textures
  cairo_font_options_set_hint_style(options, CAIRO_HINT_STYLE_SLIGHT);
  cairo_font_options_set_hint_metrics(options, CAIRO_HINT_METRICS_ON);
  pango_cairo_context_set_font_options(context_, options);
  cairo_font_options_destroy(options);
  pango_cairo_context_set_resolution(context_, 96.0);
}

RunCache::~RunCache() {
  clear();
  impl_.reset();
  g_object_unref(context_);
  g_object_unref(fontmap_);
}

PangoLayout* RunCache::make_layout(std::string_view text, const RunStyle& style) {
  return impl_->make_layout_impl(context_, text, style, false);
}

float RunCache::measure(std::string_view text, const RunStyle& style) {
  const StyleKey sk = make_style_key(style, /*force_unwrapped=*/true);
  const uint64_t h = hash_run_key(sk, style.family, text);
  if (Impl::Entry* e = impl_->find_run(h, sk, style.family, text)) return e->run.size().x;
  if (const float* w = impl_->find_width(h, sk, style.family, text)) return *w;
  PangoLayout* layout = impl_->make_layout_impl(context_, text, style, /*force_unwrapped=*/true);
  PangoRectangle logical;
  pango_layout_get_pixel_extents(layout, nullptr, &logical);
  g_object_unref(layout);
  const float w = float(logical.width) / style.scale;
  impl_->insert_width(h, sk, style.family, text, w);
  return w;
}

RunCache::Metrics RunCache::metrics(const RunStyle& style) {
  MetricsKey mk;
  mk.size_q = quantize(style.size, 100.0);
  mk.scale_q = quantize(style.scale, 1000.0);
  mk.weight = static_cast<int32_t>(style.weight);
  mk.effective_mono = style.family.empty() && style.monospace;
  const uint64_t h = hash_metrics_key(mk, style.family);
  if (const Metrics* m = impl_->find_metrics(h, mk, style.family)) return *m;
  const PangoFontDescription* desc = impl_->get_font_desc(style, 1.0f);
  PangoFontMetrics* m = pango_context_get_metrics(context_, desc, nullptr);
  Metrics out;
  out.ascent = float(pango_font_metrics_get_ascent(m)) / PANGO_SCALE / style.scale;
  out.descent = float(pango_font_metrics_get_descent(m)) / PANGO_SCALE / style.scale;
  pango_font_metrics_unref(m);
  impl_->insert_metrics(h, mk, style.family, out);
  return out;
}

TextRun RunCache::rasterize(std::string_view text, const RunStyle& style) {
  TextRun run;
  run.scale = style.scale;
  PangoLayout* layout = impl_->make_layout_impl(context_, text, style, false);
  PangoRectangle logical;
  if (style.fit_slot > 0 && !style.wrap) {
    PangoRectangle ink;
    pango_layout_get_pixel_extents(layout, &ink, &logical);
    // Fit text: shrink only the runs whose ink would overflow the slot.
    const float slot_px = style.fit_slot * style.scale;
    for (float f : {0.95f, 0.90f, 0.85f}) {
      if (float(ink.height) <= slot_px) break;
      pango_layout_set_font_description(layout, impl_->get_font_desc(style, f));
      pango_layout_get_pixel_extents(layout, &ink, &logical);
      run.shrink = f;
    }
  } else {
    pango_layout_get_pixel_extents(layout, nullptr, &logical);
  }
  const bool boxed = style.max_width > 0 && (style.wrap || style.align == Align::kEnd);
  int width = logical.width;
  if (boxed) width = std::max(width, static_cast<int>(style.max_width * style.scale));
  run.px_w = std::max(1, width);
  run.px_h = std::max(1, logical.height);
  run.lines = pango_layout_get_line_count(layout);
  run.ellipsized = pango_layout_is_ellipsized(layout);
  if (PangoLayoutLine* first = pango_layout_get_line_readonly(layout, 0))
    run.rtl = pango_layout_line_get_resolved_direction(first) == PANGO_DIRECTION_RTL;
  run.baseline = (float(pango_layout_get_baseline(layout)) / PANGO_SCALE - float(logical.y)) / style.scale;

  if (may_need_color(text)) {
    // ARGB pass with a black source: pixels with any colour came from a colour glyph and go to the
    // RGBA layer (un-premultiplied); pure black/alpha pixels form the tinted mask as usual.
    cairo_surface_t* argb = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, run.px_w, run.px_h);
    cairo_t* cr = cairo_create(argb);
    cairo_set_source_rgba(cr, 0, 0, 0, 1);
    cairo_move_to(cr, boxed ? 0 : -logical.x, -logical.y);
    pango_cairo_show_layout(cr, layout);
    cairo_destroy(cr);
    cairo_surface_flush(argb);
    const unsigned char* src = cairo_image_surface_get_data(argb);
    const int stride = cairo_image_surface_get_stride(argb);
    std::vector<unsigned char> mask(size_t(run.px_w) * size_t(run.px_h));
    std::vector<unsigned char> rgba(mask.size() * 4);
    bool any_color = false;
    for (int y = 0; y < run.px_h; ++y) {
      for (int x = 0; x < run.px_w; ++x) {
        uint32_t px = 0;
        std::memcpy(&px, src + size_t(y) * size_t(stride) + size_t(x) * 4, 4);  // native-endian ARGB
        const uint32_t a = px >> 24;
        const uint32_t r = (px >> 16) & 0xFF;
        const uint32_t g = (px >> 8) & 0xFF;
        const uint32_t b = px & 0xFF;
        const size_t i = size_t(y) * size_t(run.px_w) + size_t(x);
        if (r == 0 && g == 0 && b == 0) {
          mask[i] = static_cast<unsigned char>(a);
        } else {
          any_color = true;
          rgba[i * 4 + 0] = static_cast<unsigned char>(std::min<uint32_t>(255, r * 255 / a));
          rgba[i * 4 + 1] = static_cast<unsigned char>(std::min<uint32_t>(255, g * 255 / a));
          rgba[i * 4 + 2] = static_cast<unsigned char>(std::min<uint32_t>(255, b * 255 / a));
          rgba[i * 4 + 3] = static_cast<unsigned char>(a);
        }
      }
    }
    cairo_surface_destroy(argb);
    g_object_unref(layout);
    run.texture = textures_.upload_alpha(mask.data(), run.px_w, run.px_h, run.px_w, 0);
    if (any_color) run.color_texture = textures_.upload_rgba(rgba.data(), run.px_w, run.px_h);
    return run;
  }

  const int stride = cairo_format_stride_for_width(CAIRO_FORMAT_A8, run.px_w);
  cairo_surface_t* surface = nullptr;
  const bool use_scratch = stride > 0 && size_t(stride) <= kMaxScratchBytes / size_t(run.px_h);
  if (use_scratch) {
    const size_t need = size_t(stride) * size_t(run.px_h);
    if (impl_->scratch_a8.size() < need) impl_->scratch_a8.resize(need);
    std::memset(impl_->scratch_a8.data(), 0, need);
    surface = cairo_image_surface_create_for_data(impl_->scratch_a8.data(), CAIRO_FORMAT_A8, run.px_w, run.px_h, stride);
  } else {
    surface = cairo_image_surface_create(CAIRO_FORMAT_A8, run.px_w, run.px_h);
  }
  cairo_t* cr = cairo_create(surface);
  cairo_set_source_rgba(cr, 0, 0, 0, 1);
  cairo_move_to(cr, boxed ? 0 : -logical.x, -logical.y);
  pango_cairo_show_layout(cr, layout);
  cairo_destroy(cr);
  cairo_surface_flush(surface);
  g_object_unref(layout);
  run.texture = textures_.upload_alpha(cairo_image_surface_get_data(surface), run.px_w, run.px_h,
                                       cairo_image_surface_get_stride(surface), 0);
  cairo_surface_destroy(surface);
  return run;
}

const TextRun* RunCache::try_get(std::string_view text, const RunStyle& style) {
  const StyleKey sk = make_style_key(style);
  const uint64_t h = hash_run_key(sk, style.family, text);
  if (Impl::Entry* e = impl_->find_run(h, sk, style.family, text)) {
    impl_->lru_touch(e, frame_);
    return &e->run;
  }
  if (spent_ms_ >= budget_ms_) {
    ++deferred_;
    return nullptr;
  }
  const auto t0 = std::chrono::steady_clock::now();
  TextRun run = rasterize(text, style);
  spent_ms_ += ms_since(t0);
  ++cold_;
  auto* e = new Impl::Entry;
  e->run = run;
  e->style = sk;
  e->family = style.family;
  e->text.assign(text);
  e->hash = h;
  e->frame = frame_;
  bytes_ += run.bytes();
  impl_->lru_push_front(e);
  impl_->insert_run_slot(h, e);
  ++size_;
  return &e->run;
}

const TextRun& RunCache::get(std::string_view text, const RunStyle& style) {
  const StyleKey sk = make_style_key(style);
  const uint64_t h = hash_run_key(sk, style.family, text);
  if (Impl::Entry* e = impl_->find_run(h, sk, style.family, text)) {
    impl_->lru_touch(e, frame_);
    return e->run;
  }
  const auto t0 = std::chrono::steady_clock::now();
  TextRun run = rasterize(text, style);
  spent_ms_ += ms_since(t0);
  ++cold_;
  auto* e = new Impl::Entry;
  e->run = run;
  e->style = sk;
  e->family = style.family;
  e->text.assign(text);
  e->hash = h;
  e->frame = frame_;
  bytes_ += run.bytes();
  impl_->lru_push_front(e);
  impl_->insert_run_slot(h, e);
  ++size_;
  return e->run;
}

void RunCache::new_frame(double cold_budget_ms) {
  ++frame_;
  budget_ms_ = cold_budget_ms;
  spent_ms_ = 0;
  cold_ = 0;
  deferred_ = 0;
  // Evict from the cold end; never a run used in the previous frame (it is still on screen).
  while (bytes_ > byte_budget && impl_->lru_tail != nullptr) {
    Impl::Entry* victim = impl_->lru_tail;
    if (victim->frame + 1 >= frame_) break;
    impl_->lru_unlink(victim);
    impl_->erase_run_slot(victim->hash, victim);
    bytes_ -= victim->run.bytes();
    release_texture(victim->run.texture);
    release_texture(victim->run.color_texture);
    delete victim;
    --size_;
  }
}

size_t RunCache::index_at(std::string_view text, const RunStyle& style, ImVec2 point) {
  if (text.empty()) return 0;
  const Impl::HitEntry& h = impl_->get_hit_layout(context_, text, style);
  const int x = static_cast<int>((point.x * style.scale - float(h.dx)) * PANGO_SCALE);
  const int y = static_cast<int>((point.y * style.scale - float(h.dy)) * PANGO_SCALE);
  int index = 0;
  int trailing = 0;
  pango_layout_xy_to_index(h.layout, x, y, &index, &trailing);
  // trailing: characters to the end of the grapheme when the point is on its trailing half.
  const char* s = text.data();
  const char* end = s + text.size();
  const char* p = s + std::clamp(index, 0, static_cast<int>(text.size()));
  for (; trailing > 0 && p < end; --trailing) p = g_utf8_next_char(p);
  return static_cast<size_t>(std::min(p, end) - s);
}

void RunCache::range_boxes(std::string_view text, const RunStyle& style, size_t begin, size_t end, bool through_end,
                           float break_w, std::vector<TextBox>& out) {
  out.clear();
  end = std::min(end, text.size());
  if (begin >= end && !through_end) return;
  const Impl::HitEntry& h = impl_->get_hit_layout(context_, text, style);
  const float s = style.scale;
  auto box = [&](int x0, int x1, int y0, int y1) {  // Pango units in layout space → run-relative logical px
    out.push_back({(float(x0) / PANGO_SCALE + float(h.dx)) / s, (float(y0) / PANGO_SCALE + float(h.dy)) / s,
                   (float(x1) / PANGO_SCALE + float(h.dx)) / s, (float(y1) / PANGO_SCALE + float(h.dy)) / s});
  };
  PangoLayoutIter* it = pango_layout_get_iter(h.layout);
  do {
    PangoLayoutLine* line = pango_layout_iter_get_line_readonly(it);
    const auto ls = static_cast<size_t>(line->start_index);
    const size_t le = ls + static_cast<size_t>(line->length);  // excludes the paragraph delimiter
    if (ls > end) break;
    int y0 = 0;
    int y1 = 0;
    pango_layout_iter_get_line_yrange(it, &y0, &y1);
    const size_t a = std::max(begin, ls);
    const size_t b = std::min(end, le);
    if (a < b) {
      int* ranges = nullptr;
      int n = 0;
      pango_layout_line_get_x_ranges(line, static_cast<int>(a), static_cast<int>(b), &ranges, &n);
      for (int i = 0; i < n; ++i) box(ranges[2 * i], ranges[2 * i + 1], y0, y1);
      g_free(ranges);
    }
    // The hard line break after this line is selected: inside the text, or after it (through_end).
    const bool hard_break = le < text.size() && text[le] == '\n';
    if (begin <= le && ((hard_break && end > le) || (le == text.size() && through_end))) {
      PangoRectangle extent;  // index_to_x is line-relative; the line's offset is in its extents
      pango_layout_iter_get_line_extents(it, nullptr, &extent);
      int x = 0;
      pango_layout_line_index_to_x(line, static_cast<int>(le), 0, &x);
      x += extent.x;
      const int w = static_cast<int>(break_w * s * PANGO_SCALE);
      const bool rtl = pango_layout_line_get_resolved_direction(line) == PANGO_DIRECTION_RTL;
      box(rtl ? x - w : x, rtl ? x : x + w, y0, y1);
    }
  } while (pango_layout_iter_next_line(it));
  pango_layout_iter_free(it);
}

std::pair<size_t, size_t> RunCache::word_at(std::string_view text, const RunStyle& style, size_t offset) {
  if (text.empty()) return {0, 0};
  const Impl::HitEntry& h = impl_->get_hit_layout(context_, text, style);
  int n = 0;  // characters + 1
  const PangoLogAttr* attrs = pango_layout_get_log_attrs_readonly(h.layout, &n);
  const char* s = text.data();
  const long chars = n - 1;
  const long ci = std::min<long>(g_utf8_pointer_to_offset(s, s + std::min(offset, text.size())), chars);
  auto bytes = [&](long a, long b) {
    const size_t ba = a == chars ? text.size() : static_cast<size_t>(g_utf8_offset_to_pointer(s, a) - s);
    const size_t bb = b == chars ? text.size() : static_cast<size_t>(g_utf8_offset_to_pointer(s, b) - s);
    return std::pair<size_t, size_t>{ba, bb};
  };
  // Inside a word: the nearest word start at or before ci with no word end between (ci itself may be
  // the word's end, when the click fell on the trailing half of its last character).
  for (long j = ci; j >= 0; --j) {
    if (attrs[j].is_word_start) {
      long e = j + 1;
      while (e < chars && !attrs[e].is_word_end) ++e;
      if (e >= ci) return bytes(j, e);
      break;
    }
    if (attrs[j].is_word_end && j < ci) break;
  }
  // Otherwise the grapheme at ci (the last one past the end).
  long a = std::min(ci, chars - 1);
  while (a > 0 && !attrs[a].is_cursor_position) --a;
  long b = a + 1;
  while (b < chars && !attrs[b].is_cursor_position) ++b;
  return bytes(a, b);
}

void RunCache::clear() {
  for (Impl::HitEntry* h = impl_->hits_head; h != nullptr;) {
    Impl::HitEntry* next = h->next;
    g_object_unref(h->layout);
    delete h;
    h = next;
  }
  impl_->hits_head = impl_->hits_tail = nullptr;
  impl_->hits_count = 0;

  impl_->width_slots.clear();
  impl_->width_count = 0;

  for (Impl::Entry* e = impl_->lru_head; e != nullptr;) {
    Impl::Entry* next = e->next;
    release_texture(e->run.texture);
    release_texture(e->run.color_texture);
    delete e;
    e = next;
  }
  impl_->lru_head = impl_->lru_tail = nullptr;
  impl_->run_slots.clear();
  impl_->run_count = 0;
  bytes_ = 0;
  size_ = 0;
}

}  // namespace imgui_accesskit::text
