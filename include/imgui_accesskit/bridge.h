// Dear ImGui → AccessKit bridge (AT-SPI on Linux, UI Automation on Windows). The UI layer declares nodes every frame
// with explicit roles; containers nest with push/pop. end_frame() publishes the tree only when it changed. AccessKit
// actions arrive on AccessKit's thread and are marshalled to the UI thread as an SDL user event.
// Rules: levels are one-based here and passed to AccessKit as level − 1;
// relation targets must exist in the same frame; node ids are unique per frame (a repeat gets a
// derived id and is counted in duplicate_ids(); tests fail on any repeat).
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <SDL3/SDL.h>

#ifdef _WIN32
struct accesskit_windows_subclassing_adapter;
#elif defined(__APPLE__)
struct accesskit_macos_subclassing_adapter;
#else
struct accesskit_unix_adapter;
#endif
struct accesskit_tree_update;
struct accesskit_action_request;

namespace imgui_accesskit {

// AccessKit roles, mapped to accesskit_role in bridge.cc (callers never include accesskit.h).
enum class Role : uint8_t {
  kWindow, kGroup, kLabel, kButton, kToolbar, kTree, kTreeItem, kTabList, kTab, kTable, kRow, kRowHeader,
  kCell, kColumnHeader, kHeading, kDocument, kParagraph, kTextInput, kSearchInput, kPasswordInput, kStatus, kAlert, kAlertDialog, kMenu,
  kMenuItem, kMenuItemRadio, kMenuItemCheckBox, kDialog, kSplitter, kList, kListItem, kScrollView, kTextRun, kLink,
  kImage, kCaption,  // mirrored CEF content (cef_tree.h)
  kCheckBox, kRadioButton, kComboBox,  // `checked` carries a check box's or radio button's state
  kComplementary, kNote,
};

// A caret position in AccessKit's text model: a character index (not bytes) within a kTextRun node.
struct TextPosition {
  uint64_t node = 0;  // 0 = unset
  size_t character = 0;
  bool operator==(const TextPosition&) const = default;
};

struct Node {
  uint64_t id = 0;
  Role role = Role::kGroup;
  std::string key;  // stable widget key (tests, logs)
  std::string label, description, value;
  std::string url;  // kLink (http/https/mailto, validated by the CEF mirror)
  std::string language;  // BCP 47 tag (AccessKit language); the root carries the UI language
  float x0 = 0, y0 = 0, x1 = 0, y1 = 0;  // physical px, window relative
  int selected = -1, expanded = -1, toggled = -1, checked = -1;  // -1 = not applicable
  int live = 0;        // 0 off, 1 polite, 2 assertive
  int level = 0;       // one-based heading / tree level (0 = none)
  int has_popup = 0;   // 1 menu, 2 listbox, 3 dialog
  int orientation = 0; // 1 horizontal, 2 vertical
  bool modal = false, disabled = false;
  // The entered value was refused (AccessKit invalid; AT-SPI invalid-entry where the adapter maps it, which stock
  // accesskit_atspi_common 0.21.1 does not). Say why in the description as well.
  bool invalid = false;
  int actions = 0;     // Bridge::kClick | Bridge::kFocus | Bridge::kSetValue
  double numeric = -1, numeric_min = -1, numeric_max = -1;  // splitters: < 0 = unset
  int64_t row_index = -1, row_count = -1;  // table rows / table size (AccessKit row_index/row_count)
  uint64_t active_descendant = 0;
  // Text: a kTextRun is one line; `value` holds its text (ending in '\n' at a hard line
  // break) and character_lengths the UTF-8 bytes of each character. A text root (kDocument, a text
  // input) names its selection by TextRun descendants; an invalid one is dropped in end_frame().
  std::vector<uint8_t> character_lengths;
  TextPosition selection_anchor, selection_focus;
  std::vector<uint64_t> controls, described_by, labelled_by;
  std::vector<uint64_t> children;
  bool operator==(const Node&) const = default;
};

class Bridge {
 public:
  // kSetValue: an editable text field takes its whole contents from an assistive technology (AccessKit SetValue with
  // a string: AT-SPI EditableText.SetTextContents, UIA ValuePattern.SetValue; screen readers and voice control).
  static constexpr int kClick = 1, kFocus = 2, kSetValue = 4;
  // Creates the AccessKit platform adapter. Linux: the Unix adapter (it activates when an AT asks the registry);
  // `window` is not used. Windows: the subclassing adapter on the window's HWND (it answers WM_GETOBJECT and tracks
  // the window's focus itself), which AccessKit accepts only while the window is hidden: call start() after
  // SDL_CreateWindow(SDL_WINDOW_HIDDEN) and before showing it (a shown window is refused, start() returns false).
  // false if the adapter could not be created; the application keeps running without accessibility then.
  // `title` labels the root node.
  bool start(SDL_Window* window, std::string_view title);
  void stop();
  ~Bridge() { stop(); }
  // The UI language on the root node (WCAG 3.1.1), a BCP 47 tag such as "en-US"; empty = none.
  // Defaults to locale_language().
  void set_language(std::string tag) { language_ = std::move(tag); }
  const std::string& language() const { return language_; }
  // The process locale as a BCP 47 tag: LC_ALL, else LC_MESSAGES, else LANG ("de_DE.UTF-8@euro"
  // → "de-DE"); "C", "POSIX" or unset → "en".
  static std::string locale_language();
  Bridge() = default;
  Bridge(const Bridge&) = delete;  // owns the adapter; AccessKit holds `this`
  Bridge& operator=(const Bridge&) = delete;

  // Frame protocol. scale = framebuffer px per logical px; window size in logical px.
  void begin_frame(float scale, float width, float height);
  // The returned reference is valid only until the next add()/push(): keep the id, not the reference.
  Node& add(uint64_t id, Role role, std::string_view key, std::string_view label, int actions = 0);
  Node& push(uint64_t id, Role role, std::string_view key, std::string_view label);
  void pop();  // a container without its own rect covers its children
  Node& top() { return nodes_[parents_.back()]; }  // the innermost open container (same validity as add())
  void set_rect(Node& n, float x0, float y0, float x1, float y1);  // logical px
  void focus(uint64_t id) { frame_focus_ = id; }
  void end_frame(bool window_focused);

  // Actions arrive on AccessKit's thread (on_action) and are handed out on the UI thread from the next begin_frame():
  // take_*() is true once per action. The SDL event only wakes the UI thread; handle_event consumes it (returns true).
  bool handle_event(const SDL_Event& e);
  bool take_click(uint64_t id) { return pending_clicks_.erase(id) != 0; }
  bool take_focus(uint64_t id) { return pending_focus_.erase(id) != 0; }
  // The contents an AT set on a field (SetValue with a string; the latest one wins). Apply it before declaring the
  // node, so the frame publishes the new text. A caller takes values only for the fields it offers kSetValue on.
  bool take_set_value(uint64_t id, std::string* value);

  // Stable id from a widget key (FNV-1a), never 0 or the root id.
  static uint64_t id_of(std::string_view key);

  const std::vector<Node>& last_frame() const { return last_frame_; }
  int duplicate_ids() const { return duplicates_; }
  bool active() const { return adapter_ != nullptr; }
  // An assistive technology has asked for the tree (AccessKit activated the adapter). It stays true
  // afterwards: the adapter's deactivation is not tracked.
  bool at_active() const { return builds_.load(std::memory_order_acquire) > 0; }

  accesskit_tree_update* build_full_tree();  // AccessKit callbacks (any thread)
  accesskit_tree_update* build_update();     // Incremental update when synced, else full tree
  void on_deactivate();
  void on_action(const accesskit_action_request& request);

 private:
  struct FlatIdMap {
    static constexpr size_t kNotFound = ~size_t{0};
    struct Slot {
      uint64_t key = 0;
      uint32_t gen = 0;
      uint32_t val = 0;
    };
    std::vector<Slot> slots;
    size_t count = 0;
    uint32_t gen = 1;

    static size_t hash_index(uint64_t k, size_t mask) {
      k ^= k >> 33;
      k *= 0xff51afd7ed558ccdULL;
      k ^= k >> 33;
      return static_cast<size_t>(k) & mask;
    }

    void clear() {
      count = 0;
      if (++gen == 0) {
        for (Slot& s : slots) s.gen = 0;
        gen = 1;
      }
    }

    void rehash(size_t new_cap) {
      std::vector<Slot> next(new_cap);
      const size_t mask = new_cap - 1;
      for (const Slot& s : slots) {
        if (s.gen != gen) continue;
        size_t idx = hash_index(s.key, mask);
        while (next[idx].gen == 1) idx = (idx + 1) & mask;
        next[idx] = {s.key, 1, s.val};
      }
      slots.swap(next);
      gen = 1;
    }

    bool insert(uint64_t key, uint32_t val) {
      if (slots.empty()) {
        rehash(64);
      } else if ((count + 1) * 10 >= slots.size() * 6) {
        rehash(slots.size() * 2);
      }
      const size_t mask = slots.size() - 1;
      size_t idx = hash_index(key, mask);
      while (slots[idx].gen == gen) {
        if (slots[idx].key == key) return false;
        idx = (idx + 1) & mask;
      }
      slots[idx] = {key, gen, val};
      ++count;
      return true;
    }

    size_t find_index(uint64_t key) const {
      if (slots.empty() || count == 0) return kNotFound;
      const size_t mask = slots.size() - 1;
      for (size_t idx = hash_index(key, mask); slots[idx].gen == gen; idx = (idx + 1) & mask) {
        if (slots[idx].key == key) return slots[idx].val;
      }
      return kNotFound;
    }

    bool contains(uint64_t key) const { return find_index(key) != kNotFound; }
  };

  Node& acquire_node();
  accesskit_tree_update* build_full_tree_locked();

  SDL_Window* window_ = nullptr;
  std::string title_;
  std::string language_ = locale_language();
#ifdef _WIN32
  accesskit_windows_subclassing_adapter* adapter_ = nullptr;
#elif defined(__APPLE__)
  accesskit_macos_subclassing_adapter* adapter_ = nullptr;
#else
  accesskit_unix_adapter* adapter_ = nullptr;
#endif
  Uint32 event_type_ = 0;
  float scale_ = 1;
  std::vector<Node> nodes_, last_frame_;
  size_t node_count_ = 0;
  std::vector<size_t> parents_, node_parent_, pending_diff_;
  std::vector<uint8_t> parent_has_rect_;
  FlatIdMap frame_ids_, old_index_map_;
  std::set<uint64_t> pending_clicks_, pending_focus_;
  std::map<uint64_t, std::string> pending_values_;
  uint64_t frame_focus_ = 0, last_focus_ = 0;
  bool has_frame_ = false;
  int duplicates_ = 0;
  std::mutex mu_;  // guards published_*, diff_*, adapter_*, incoming_
  struct Incoming {
    uint64_t node;
    int action;
    std::string value;
  };
  std::vector<Incoming> incoming_, drained_incoming_;  // actions from AccessKit's thread, drained by begin_frame()
  std::atomic<bool> has_incoming_{false};
  std::vector<Node> published_;
  uint64_t published_focus_ = 0;
  uint64_t published_gen_ = 1;
  uint64_t adapter_gen_ = 0;
  bool adapter_needs_full_ = true;
  uint64_t diff_from_gen_ = 0, diff_to_gen_ = 0;
  std::vector<size_t> diff_indices_;
  std::atomic<int> builds_{0};
  int reported_builds_ = -1;
  bool reported_focus_ = false;
};

}  // namespace imgui_accesskit
