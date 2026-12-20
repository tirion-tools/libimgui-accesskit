// Pango single-line editor. The text stays UTF-8;
// Pango does everything script-dependent: shaping, bidi, cursor positions by grapheme cluster, visual
// caret movement, split carets, selection ranges and hit testing. SDL text and IME composition events
// are consumed directly; the caret rectangle is published through ImGui's PlatformImeData so the SDL3
// backend positions the IME window. ImGui InputText is never used for user text.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <SDL3/SDL.h>

#include "imgui.h"

using PangoContext = struct _PangoContext;  // NOLINT(bugprone-reserved-identifier)
using PangoLayout = struct _PangoLayout;    // NOLINT(bugprone-reserved-identifier)

namespace imgui_accesskit::text {

class RunCache;

struct LineEditColors {
  ImU32 text, placeholder, field, border, focus_ring, selection, caret, preedit_underline;
};

class LineEdit {
 public:
  LineEdit(RunCache& cache, std::string placeholder);
  ~LineEdit();
  LineEdit(const LineEdit&) = delete;
  LineEdit& operator=(const LineEdit&) = delete;

  const std::string& text() const { return text_; }
  void set_text(const std::string& text);
  int cursor() const { return cursor_; }  // byte offsets into text()
  int anchor() const { return anchor_; }
  std::string selected_text() const;
  void set_focused(bool on) {
    focused_ = on;
    if (!on) {
      touch_menu_open_ = false;
      hold_pending_ = false;
      drag_handle_ = DragHandle::kNone;
    }
  }
  bool focused() const { return focused_; }
  // Enables mobile touch interactions: long-press word selection, draggable selection handles, and a floating
  // Cut/Copy/Paste/Select-all action pill. Default false so desktop mouse/keyboard behaviour is unchanged.
  void set_touch_mode(bool on) {
    touch_mode_ = on;
    if (!on) {
      touch_menu_open_ = false;
      hold_pending_ = false;
      drag_handle_ = DragHandle::kNone;
    }
  }
  bool touch_mode() const { return touch_mode_; }
  bool touch_menu_open() const { return touch_menu_open_; }
  void dismiss_touch_menu() { touch_menu_open_ = false; }
  void select_word_at(int byte_index);
  void select_all();
  bool copy_selection();
  bool cut_selection();
  bool paste_clipboard();
  // Advances the long-press timer (called automatically from draw() with SDL_GetTicks(); exposed for deterministic tests).
  void update_touch_hold(uint64_t now_ms);
  void set_font(const std::string& family, float size_px);  // default "Noto Sans", 14 logical px
  // Passphrase field: every character is drawn as a bullet of the same UTF-8 length (so Pango's indices stay the
  // model's), IME composition is not shown, and copy/cut do nothing. set_text("") wipes the old text.
  void set_masked(bool on) {
    masked_ = on;
    dirty_ = true;
  }
  // Bumped on every text change (callers re-filter when it moves).
  unsigned revision() const { return revision_; }

  // Consumes key, text, IME and pointer events aimed at the field; true if consumed.
  bool handle_event(const SDL_Event& e);
  // Lays out the field at the ImGui cursor (width in logical px). Inside an ImGui window.
  void draw(const char* id, float width, float height, const LineEditColors& colors);
  ImVec4 field_rect() const { return field_; }  // x, y, w, h in window coordinates
  ImVec4 caret_rect() const { return caret_rect_; }  // x, y, w, h of visual caret in window coordinates

 private:
  enum class DragHandle : uint8_t { kNone, kAnchor, kCursor };
  enum class TouchAction : uint8_t { kCut, kCopy, kPaste, kSelectAll };
  struct TouchMenuButton {
    TouchAction action = TouchAction::kCopy;
    const char* label = "";
    ImVec4 rect{0, 0, 0, 0};
  };

  void ensure_layout(float scale);
  int display_index(int model_index) const;
  int model_index(int display_index) const;
  int next_cursor_pos(int byte_index, int dir);
  int word_boundary(int byte_index, int dir);
  void move_visual(int dir, bool extend);
  void collapse_or_move(int dir, bool extend);
  void insert(const std::string& s);
  void delete_range(int a, int b);
  void backspace();
  int hit_test(float window_x);
  bool base_rtl();
  void draw_touch_overlays(const LineEditColors& colors);
  void changed() {
    dirty_ = true;
    ++revision_;
  }

  PangoContext* context_ = nullptr;
  PangoLayout* layout_ = nullptr;
  std::string family_ = "Noto Sans", placeholder_;
  float size_ = 14;
  std::string text_, preedit_;
  int cursor_ = 0, anchor_ = 0, preedit_cursor_chars_ = 0;
  bool masked_ = false;
  bool focused_ = false, dirty_ = true, font_dirty_ = true, dragging_ = false;
  bool touch_mode_ = false, touch_menu_open_ = false, hold_pending_ = false;
  bool handles_visible_ = false;
  DragHandle drag_handle_ = DragHandle::kNone;
  uint64_t hold_start_ms_ = 0;
  ImVec2 hold_down_{0, 0};
  ImVec2 anchor_handle_pos_{0, 0};
  ImVec2 cursor_handle_pos_{0, 0};
  std::vector<TouchMenuButton> touch_menu_buttons_;
  unsigned revision_ = 0;
  float scale_ = 0, scroll_x_ = 0, line_h_ = 0, ascent_ = 0, baseline_ = 0;
  uint64_t texture_ = 0;
  int tex_w_ = 0, tex_h_ = 0;
  RunCache& cache_;
  ImVec2 text_origin_{0, 0};
  ImVec4 field_{0, 0, 0, 0};
  ImVec4 caret_rect_{0, 0, 0, 0};
};

}  // namespace imgui_accesskit::text
