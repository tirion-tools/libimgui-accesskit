#include "imgui_accesskit/bridge.h"

#include <algorithm>
#include <cstddef>
#include <cstdlib>
#include <string>
#include <string_view>
#include <utility>

#include <accesskit.h>
#ifdef __APPLE__
#include <objc/runtime.h>
#endif

namespace imgui_accesskit {
namespace {

constexpr uint64_t kRootId = 1;
constexpr uint64_t kFnvOffset = 14695981039346656037ULL;
constexpr uint64_t kFnvPrime = 1099511628211ULL;
constexpr size_t kNoParent = ~size_t{0};

accesskit_role to_accesskit(Role role) {
  switch (role) {
    case Role::kWindow: return ACCESSKIT_ROLE_WINDOW;
    case Role::kGroup: return ACCESSKIT_ROLE_GROUP;
    case Role::kLabel: return ACCESSKIT_ROLE_LABEL;
    case Role::kButton: return ACCESSKIT_ROLE_BUTTON;
    case Role::kToolbar: return ACCESSKIT_ROLE_TOOLBAR;
    case Role::kTree: return ACCESSKIT_ROLE_TREE;
    case Role::kTreeItem: return ACCESSKIT_ROLE_TREE_ITEM;
    case Role::kTabList: return ACCESSKIT_ROLE_TAB_LIST;
    case Role::kTab: return ACCESSKIT_ROLE_TAB;
    case Role::kTable: return ACCESSKIT_ROLE_TABLE;
    case Role::kRow: return ACCESSKIT_ROLE_ROW;
    case Role::kRowHeader: return ACCESSKIT_ROLE_ROW_HEADER;
    case Role::kCell: return ACCESSKIT_ROLE_CELL;
    case Role::kColumnHeader: return ACCESSKIT_ROLE_COLUMN_HEADER;
    case Role::kHeading: return ACCESSKIT_ROLE_HEADING;
    case Role::kDocument: return ACCESSKIT_ROLE_DOCUMENT;
    case Role::kParagraph: return ACCESSKIT_ROLE_PARAGRAPH;
    case Role::kTextInput: return ACCESSKIT_ROLE_TEXT_INPUT;
    case Role::kSearchInput: return ACCESSKIT_ROLE_SEARCH_INPUT;
    case Role::kPasswordInput: return ACCESSKIT_ROLE_PASSWORD_INPUT;
    case Role::kStatus: return ACCESSKIT_ROLE_STATUS;
    case Role::kAlert: return ACCESSKIT_ROLE_ALERT;
    case Role::kAlertDialog: return ACCESSKIT_ROLE_ALERT_DIALOG;  // danger/blocking dialogs
    case Role::kMenu: return ACCESSKIT_ROLE_MENU;
    case Role::kMenuItem: return ACCESSKIT_ROLE_MENU_ITEM;
    case Role::kMenuItemRadio: return ACCESSKIT_ROLE_MENU_ITEM_RADIO;
    case Role::kMenuItemCheckBox: return ACCESSKIT_ROLE_MENU_ITEM_CHECK_BOX;
    case Role::kDialog: return ACCESSKIT_ROLE_DIALOG;
    case Role::kSplitter: return ACCESSKIT_ROLE_SPLITTER;
    case Role::kList: return ACCESSKIT_ROLE_LIST;
    case Role::kListItem: return ACCESSKIT_ROLE_LIST_ITEM;
    case Role::kScrollView: return ACCESSKIT_ROLE_SCROLL_VIEW;
    case Role::kTextRun: return ACCESSKIT_ROLE_TEXT_RUN;
    case Role::kLink: return ACCESSKIT_ROLE_LINK;
    case Role::kImage: return ACCESSKIT_ROLE_IMAGE;
    case Role::kCaption: return ACCESSKIT_ROLE_CAPTION;
    case Role::kCheckBox: return ACCESSKIT_ROLE_CHECK_BOX;
    case Role::kRadioButton: return ACCESSKIT_ROLE_RADIO_BUTTON;
    case Role::kComboBox: return ACCESSKIT_ROLE_COMBO_BOX;
    case Role::kComplementary: return ACCESSKIT_ROLE_COMPLEMENTARY;
    case Role::kNote: return ACCESSKIT_ROLE_NOTE;
  }
  return ACCESSKIT_ROLE_UNKNOWN;
}

void reset_node(Node& n) {
  n.id = 0;
  n.role = Role::kGroup;
  n.key.clear();
  n.label.clear();
  n.description.clear();
  n.value.clear();
  n.url.clear();
  n.language.clear();
  n.x0 = n.y0 = n.x1 = n.y1 = 0;
  n.selected = n.expanded = n.toggled = n.checked = -1;
  n.live = 0;
  n.level = 0;
  n.has_popup = 0;
  n.orientation = 0;
  n.modal = n.disabled = n.invalid = false;
  n.actions = 0;
  n.numeric = n.numeric_min = n.numeric_max = -1;
  n.row_index = n.row_count = -1;
  n.active_descendant = 0;
  n.character_lengths.clear();
  n.selection_anchor = {};
  n.selection_focus = {};
  n.controls.clear();
  n.described_by.clear();
  n.labelled_by.clear();
  n.children.clear();
}

bool has_selection(const Node& n) { return n.selection_anchor.node != 0 || n.selection_focus.node != 0; }

accesskit_node* serialize_node(const Node& n) {
  accesskit_node* node = accesskit_node_new(to_accesskit(n.role));
  if (!n.label.empty()) accesskit_node_set_label(node, n.label.c_str());
  if (!n.description.empty()) accesskit_node_set_description(node, n.description.c_str());
  if (!n.url.empty()) accesskit_node_set_url(node, n.url.c_str());
  if (!n.language.empty()) accesskit_node_set_language(node, n.language.c_str());
  // AccessKit unwraps a TextRun's value (a panic on its thread otherwise), so an empty run keeps "".
  if (!n.value.empty() || n.role == Role::kTextRun) {
    accesskit_node_set_value(node, n.value.c_str());
  } else if (n.role == Role::kLabel && !n.label.empty()) {
    // AccessKit names a Label from its value (static text): without it the AT-SPI name is empty.
    accesskit_node_set_value(node, n.label.c_str());
  }
  accesskit_node_set_bounds(node, accesskit_rect{n.x0, n.y0, n.x1, n.y1});
  if ((n.actions & Bridge::kClick) != 0) accesskit_node_add_action(node, ACCESSKIT_ACTION_CLICK);
  if ((n.actions & Bridge::kFocus) != 0) accesskit_node_add_action(node, ACCESSKIT_ACTION_FOCUS);
  if ((n.actions & Bridge::kSetValue) != 0) accesskit_node_add_action(node, ACCESSKIT_ACTION_SET_VALUE);
  if (n.selected >= 0) accesskit_node_set_selected(node, n.selected == 1);
  if (n.expanded >= 0) accesskit_node_set_expanded(node, n.expanded == 1);
  if (n.live == 1) accesskit_node_set_live(node, ACCESSKIT_LIVE_POLITE);
  if (n.live == 2) accesskit_node_set_live(node, ACCESSKIT_LIVE_ASSERTIVE);
  if (n.live != 0) accesskit_node_set_live_atomic(node);
  if (n.modal) accesskit_node_set_modal(node);
  if (n.disabled) accesskit_node_set_disabled(node);
  if (n.invalid) accesskit_node_set_invalid(node, ACCESSKIT_INVALID_TRUE);
  // Node levels are one-based like ARIA and AT-SPI; AccessKit's level is zero-based.
  if (n.level > 0) accesskit_node_set_level(node, static_cast<size_t>(n.level - 1));
  if (n.has_popup == 1) accesskit_node_set_has_popup(node, ACCESSKIT_HAS_POPUP_MENU);
  if (n.has_popup == 2) accesskit_node_set_has_popup(node, ACCESSKIT_HAS_POPUP_LISTBOX);
  if (n.has_popup == 3) accesskit_node_set_has_popup(node, ACCESSKIT_HAS_POPUP_DIALOG);
  if (n.toggled >= 0) accesskit_node_set_toggled(node, n.toggled != 0 ? ACCESSKIT_TOGGLED_TRUE : ACCESSKIT_TOGGLED_FALSE);
  if (n.checked >= 0) accesskit_node_set_toggled(node, n.checked != 0 ? ACCESSKIT_TOGGLED_TRUE : ACCESSKIT_TOGGLED_FALSE);
  // Relations were filtered against this frame's ids in end_frame().
  if (n.active_descendant != 0) accesskit_node_set_active_descendant(node, n.active_descendant);
  if (!n.controls.empty()) accesskit_node_set_controls(node, n.controls.size(), n.controls.data());
  if (!n.described_by.empty()) accesskit_node_set_described_by(node, n.described_by.size(), n.described_by.data());
  if (!n.labelled_by.empty()) accesskit_node_set_labelled_by(node, n.labelled_by.size(), n.labelled_by.data());
  if (n.numeric >= 0) accesskit_node_set_numeric_value(node, n.numeric);
  if (n.numeric_min >= 0) accesskit_node_set_min_numeric_value(node, n.numeric_min);
  if (n.numeric_max >= 0) accesskit_node_set_max_numeric_value(node, n.numeric_max);
  if (n.row_index >= 0) accesskit_node_set_row_index(node, static_cast<size_t>(n.row_index));
  if (n.row_count >= 0) accesskit_node_set_row_count(node, static_cast<size_t>(n.row_count));
  if (n.orientation == 1) accesskit_node_set_orientation(node, ACCESSKIT_ORIENTATION_HORIZONTAL);
  if (n.orientation == 2) accesskit_node_set_orientation(node, ACCESSKIT_ORIENTATION_VERTICAL);
  if (!n.character_lengths.empty())
    accesskit_node_set_character_lengths(node, n.character_lengths.size(), n.character_lengths.data());
  // Positions were validated against this frame's TextRuns in end_frame().
  if (has_selection(n))
    accesskit_node_set_text_selection(node, accesskit_text_selection{{n.selection_anchor.node, n.selection_anchor.character},
                                                                     {n.selection_focus.node, n.selection_focus.character}});
  for (uint64_t child : n.children) accesskit_node_push_child(node, child);
  return node;
}

accesskit_tree_update* activation_cb(void* user) { return static_cast<Bridge*>(user)->build_full_tree(); }
accesskit_tree_update* update_cb(void* user) { return static_cast<Bridge*>(user)->build_update(); }
void action_cb(accesskit_action_request* request, void* user) {
  static_cast<Bridge*>(user)->on_action(*request);
  accesskit_action_request_free(request);
}
#if !defined(_WIN32) && !defined(__APPLE__)
void deactivation_cb(void* user) { static_cast<Bridge*>(user)->on_deactivate(); }
#endif

}  // namespace

std::string Bridge::locale_language() {
  const char* v = nullptr;
  for (const char* name : {"LC_ALL", "LC_MESSAGES", "LANG"}) {
    v = std::getenv(name);
    if (v != nullptr && *v != '\0') break;
  }
  std::string s = v != nullptr ? v : "";
#ifdef _WIN32
  // Windows sets none of them: the user's default locale ("de-DE"), ASCII by definition.
  if (s.empty()) {
    wchar_t name[LOCALE_NAME_MAX_LENGTH];
    if (GetUserDefaultLocaleName(name, LOCALE_NAME_MAX_LENGTH) > 0)
      for (const wchar_t* p = name; *p != L'\0'; ++p) s += *p < 0x80 ? static_cast<char>(*p) : '?';
  }
#endif
  s = s.substr(0, s.find_first_of(".@"));  // drop the codeset and the modifier
  if (s.empty() || s == "C" || s == "POSIX") return "en";
  std::string out;
  for (char ch : s) {
    const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9');
    if (ch == '_' || ch == '-') out += '-';
    else if (ok) out += ch;
    else return "en";  // not a locale name
  }
  return out.empty() || out.front() == '-' ? "en" : out;
}

bool Bridge::start(SDL_Window* window, std::string_view title) {
  window_ = window;
  title_.assign(title);
  if (event_type_ == 0) event_type_ = SDL_RegisterEvents(1);  // 0 = none left: actions are dropped
  // Handlers run on AccessKit's threads; they only touch published_* under mu_.
#ifdef _WIN32
  if (adapter_ == nullptr && window != nullptr) {
    // AccessKit panics (aborts the process) when the window was ever shown: refuse that case here.
    if ((SDL_GetWindowFlags(window) & SDL_WINDOW_HIDDEN) == 0) return false;
    const auto hwnd = static_cast<HWND>(
        SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    if (hwnd != nullptr)
      adapter_ = accesskit_windows_subclassing_adapter_new(hwnd, activation_cb, this, action_cb, this);
  }
#elif defined(__APPLE__)
  if (adapter_ == nullptr && window != nullptr) {
    void* ns_window =
        SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr);
    if (ns_window != nullptr) {
      // Forward accessibilityFocusedUIElement from SDL's NSWindow subclass to its content view (AccessKit SDL rule).
      static std::once_flag forwarder_once;
      std::call_once(forwarder_once, [ns_window]() {
        const char* cls_name = object_getClassName(reinterpret_cast<id>(ns_window));
        if (cls_name != nullptr && *cls_name != '\0')
          accesskit_macos_add_focus_forwarder_to_window_class(cls_name);
      });
      adapter_ = accesskit_macos_subclassing_adapter_for_window(ns_window, activation_cb, this, action_cb, this);
    }
  }
#else
  if (adapter_ == nullptr)
    adapter_ = accesskit_unix_adapter_new(activation_cb, this, action_cb, this, deactivation_cb, this);
#endif
  return adapter_ != nullptr;
}

void Bridge::stop() {
#ifdef _WIN32
  if (adapter_ != nullptr) accesskit_windows_subclassing_adapter_free(adapter_);
#elif defined(__APPLE__)
  if (adapter_ != nullptr) accesskit_macos_subclassing_adapter_free(adapter_);
#else
  if (adapter_ != nullptr) accesskit_unix_adapter_free(adapter_);
#endif
  adapter_ = nullptr;
  {
    std::lock_guard<std::mutex> lock(mu_);
    adapter_gen_ = 0;
    adapter_needs_full_ = true;
  }
  reported_builds_ = -1;
}

Node& Bridge::acquire_node() {
  if (node_count_ < nodes_.size()) {
    Node& n = nodes_[node_count_++];
    reset_node(n);
    return n;
  }
  ++node_count_;
  return nodes_.emplace_back();
}

void Bridge::begin_frame(float scale, float width, float height) {
  if (has_incoming_.load(std::memory_order_acquire)) {
    drained_incoming_.clear();
    {
      std::lock_guard<std::mutex> lock(mu_);
      drained_incoming_.swap(incoming_);
      has_incoming_.store(false, std::memory_order_release);
    }
    for (Incoming& in : drained_incoming_) {
      if (in.action == ACCESSKIT_ACTION_CLICK) pending_clicks_.insert(in.node);
      if (in.action == ACCESSKIT_ACTION_FOCUS) pending_focus_.insert(in.node);
      if (in.action == ACCESSKIT_ACTION_SET_VALUE) pending_values_[in.node] = std::move(in.value);
    }
    drained_incoming_.clear();
  }
  scale_ = scale;
  node_count_ = 0;
  node_parent_.clear();
  if (node_parent_.capacity() < nodes_.size()) node_parent_.reserve(nodes_.size());
  parents_.clear();
  parent_has_rect_.clear();
  frame_focus_ = 0;
  frame_ids_.clear();
  frame_ids_.insert(kRootId, 0);

  Node& root = acquire_node();
  root.id = kRootId;
  root.role = Role::kWindow;
  root.key.assign("window");
  root.label.assign(title_);
  root.language.assign(language_);
  // The root carries the window bounds (physical px); Wayland gives no global position.
  root.x1 = width * scale;
  root.y1 = height * scale;
  node_parent_.push_back(kNoParent);
  parents_.push_back(0);
  parent_has_rect_.push_back(1);
}

Node& Bridge::add(uint64_t id, Role role, std::string_view key, std::string_view label, int actions) {
  const auto idx = static_cast<uint32_t>(node_count_);
  // AccessKit aborts on a TreeUpdate that names a child twice. A repeat is counted and gets a
  // derived id so the published tree stays valid (never 0 or the root: bit 1 is set).
  if (!frame_ids_.insert(id, idx)) {
    ++duplicates_;
    do id = (id * kFnvPrime) | 2; while (!frame_ids_.insert(id, idx));
  }
  const size_t parent_idx = parents_.back();
  nodes_[parent_idx].children.push_back(id);
  Node& n = acquire_node();
  n.id = id;
  n.role = role;
  n.key.assign(key);
  n.label.assign(label);
  n.actions = actions;
  node_parent_.push_back(parent_idx);
  return n;
}

Node& Bridge::push(uint64_t id, Role role, std::string_view key, std::string_view label) {
  add(id, role, key, label, 0);
  parents_.push_back(node_count_ - 1);
  parent_has_rect_.push_back(0);
  return nodes_[node_count_ - 1];
}

void Bridge::pop() {
  if (parents_.size() <= 1) return;  // unbalanced pop: the root stays open
  const size_t idx = parents_.back();
  const bool has_rect = parent_has_rect_.back() != 0;
  parents_.pop_back();
  parent_has_rect_.pop_back();
  Node& n = nodes_[idx];
  if (has_rect || (n.x1 > n.x0 && n.y1 > n.y0)) return;
  bool first = true;
  for (const uint64_t cid : n.children) {
    const size_t j = frame_ids_.find_index(cid);
    if (j == FlatIdMap::kNotFound) continue;
    const Node& c = nodes_[j];
    if (c.x1 <= c.x0 || c.y1 <= c.y0) continue;
    if (first) {
      n.x0 = c.x0, n.y0 = c.y0, n.x1 = c.x1, n.y1 = c.y1;
      first = false;
    } else {
      n.x0 = std::min(n.x0, c.x0), n.y0 = std::min(n.y0, c.y0);
      n.x1 = std::max(n.x1, c.x1), n.y1 = std::max(n.y1, c.y1);
    }
  }
}

void Bridge::set_rect(Node& n, float x0, float y0, float x1, float y1) {
  n.x0 = x0 * scale_, n.y0 = y0 * scale_, n.x1 = x1 * scale_, n.y1 = y1 * scale_;
  if (&n == &nodes_[parents_.back()]) parent_has_rect_.back() = 1;
}

void Bridge::end_frame(bool window_focused) {
  while (parents_.size() > 1) pop();  // close containers the ui layer left open
  auto drop_dangling = [&](std::vector<uint64_t>& ids) {
    if (!ids.empty()) std::erase_if(ids, [&](uint64_t id) { return !frame_ids_.contains(id); });
  };
  bool any_selection = false;
  for (size_t i = 0; i < node_count_; ++i) {
    Node& n = nodes_[i];
    drop_dangling(n.controls);
    drop_dangling(n.described_by);
    drop_dangling(n.labelled_by);
    if (n.active_descendant != 0 && !frame_ids_.contains(n.active_descendant)) n.active_descendant = 0;
    if (has_selection(n)) any_selection = true;
  }
  if (any_selection) {
    // AccessKit unwraps a text selection's positions (a panic on its thread otherwise): both must name a
    // TextRun of this frame below the node that carries the selection.
    auto valid = [&](size_t root_idx, const TextPosition& p) {
      const size_t idx = frame_ids_.find_index(p.node);
      if (idx == FlatIdMap::kNotFound || nodes_[idx].role != Role::kTextRun) return false;
      for (size_t up = node_parent_[idx]; up != kNoParent; up = node_parent_[up])
        if (up == root_idx) return true;
      return false;
    };
    for (size_t i = 0; i < node_count_; ++i) {
      Node& n = nodes_[i];
      if (has_selection(n) && (!valid(i, n.selection_anchor) || !valid(i, n.selection_focus)))
        n.selection_anchor = n.selection_focus = {};
    }
  }
#ifdef _WIN32
  (void)window_focused;  // the subclassing adapter follows WM_SETFOCUS/WM_KILLFOCUS of the window itself
#elif defined(__APPLE__)
  if (adapter_ != nullptr) {
    const int builds = builds_.load(std::memory_order_acquire);
    if (window_focused != reported_focus_ || builds != reported_builds_) {
      accesskit_macos_queued_events* events =
          accesskit_macos_subclassing_adapter_update_view_focus_state(adapter_, window_focused);
      if (events != nullptr) accesskit_macos_queued_events_raise(events);
      reported_focus_ = window_focused;
      reported_builds_ = builds;
    }
  }
#else
  // AccessKit reports FOCUSED only while it believes the window is focused. SDL's focus event can
  // arrive before an assistive technology activates the adapter, so re-sync after every new
  // activation and on any change of the window's input focus.
  if (adapter_ != nullptr) {
    const int builds = builds_.load(std::memory_order_acquire);
    if (window_focused != reported_focus_ || builds != reported_builds_) {
      accesskit_unix_adapter_update_window_focus_state(adapter_, window_focused);
      reported_focus_ = window_focused;
      reported_builds_ = builds;
    }
  }
#endif
  const uint64_t focus = frame_focus_ != 0 && frame_ids_.contains(frame_focus_) ? frame_focus_ : kRootId;

  pending_diff_.clear();
  bool structural_change = false;
  bool changed = false;
  if (!has_frame_) {
    changed = true;
    structural_change = true;
  } else if (node_count_ == last_frame_.size()) {
    for (size_t i = 0; i < node_count_; ++i) {
      if (nodes_[i].id != last_frame_[i].id) {
        structural_change = true;
        break;
      }
      if (nodes_[i] != last_frame_[i]) pending_diff_.push_back(i);
    }
    if (structural_change) {
      pending_diff_.clear();
      old_index_map_.clear();
      for (size_t j = 0; j < last_frame_.size(); ++j)
        old_index_map_.insert(last_frame_[j].id, static_cast<uint32_t>(j));
      for (size_t i = 0; i < node_count_; ++i) {
        const size_t j = old_index_map_.find_index(nodes_[i].id);
        if (j == FlatIdMap::kNotFound || nodes_[i] != last_frame_[j]) pending_diff_.push_back(i);
      }
    }
    changed = focus != last_focus_ || !pending_diff_.empty();
  } else {
    structural_change = true;
    old_index_map_.clear();
    for (size_t j = 0; j < last_frame_.size(); ++j)
      old_index_map_.insert(last_frame_[j].id, static_cast<uint32_t>(j));
    for (size_t i = 0; i < node_count_; ++i) {
      const size_t j = old_index_map_.find_index(nodes_[i].id);
      if (j == FlatIdMap::kNotFound || nodes_[i] != last_frame_[j]) pending_diff_.push_back(i);
    }
    changed = true;
  }

  if (!changed) {
    if (nodes_.size() > node_count_ * 2 + 64) nodes_.resize(node_count_);
    return;
  }

  const bool was_first_frame = !has_frame_;
  has_frame_ = true;
  last_focus_ = focus;
  if (nodes_.size() > node_count_) nodes_.resize(node_count_);
  last_frame_.swap(nodes_);
  {
    std::lock_guard<std::mutex> lock(mu_);
    const uint64_t prev_gen = published_gen_;
    ++published_gen_;
    published_focus_ = focus;
    if (!was_first_frame && !structural_change && published_.size() == last_frame_.size()) {
      for (const size_t idx : pending_diff_) published_[idx] = last_frame_[idx];
    } else {
      const size_t n = last_frame_.size();
      if (published_.size() > n) published_.resize(n);
      else if (published_.size() < n) published_.reserve(n);
      const size_t common = published_.size();
      for (size_t i = 0; i < common; ++i) {
        if (published_[i] != last_frame_[i]) published_[i] = last_frame_[i];
      }
      for (size_t i = common; i < n; ++i) published_.push_back(last_frame_[i]);
    }
    if (!was_first_frame) {
      diff_from_gen_ = prev_gen;
      diff_to_gen_ = published_gen_;
      diff_indices_.assign(pending_diff_.begin(), pending_diff_.end());
    } else {
      diff_from_gen_ = 0;
      diff_to_gen_ = 0;
      diff_indices_.clear();
    }
  }
#ifdef _WIN32
  // The queued UIA events are raised outside mu_: a UIA client may call back into build_full_tree().
  if (adapter_ != nullptr) {
    accesskit_windows_queued_events* events =
        accesskit_windows_subclassing_adapter_update_if_active(adapter_, update_cb, this);
    if (events != nullptr) accesskit_windows_queued_events_raise(events);
  }
#elif defined(__APPLE__)
  if (adapter_ != nullptr) {
    accesskit_macos_queued_events* events =
        accesskit_macos_subclassing_adapter_update_if_active(adapter_, update_cb, this);
    if (events != nullptr) accesskit_macos_queued_events_raise(events);
  }
#else
  if (adapter_ != nullptr) accesskit_unix_adapter_update_if_active(adapter_, update_cb, this);
#endif
}

accesskit_tree_update* Bridge::build_full_tree_locked() {
  adapter_gen_ = published_gen_;
  adapter_needs_full_ = false;
  accesskit_tree_update* update = accesskit_tree_update_with_capacity_and_focus(
      std::max<size_t>(published_.size(), 1), published_focus_ != 0 ? published_focus_ : kRootId);
  accesskit_tree_info* tree = accesskit_tree_info_new(kRootId);
  accesskit_tree_info_set_toolkit_name(tree, "Dear ImGui");
  accesskit_tree_update_set_tree_info(update, tree);
  if (published_.empty()) {
    accesskit_node* root = accesskit_node_new(ACCESSKIT_ROLE_WINDOW);
    accesskit_node_set_label(root, title_.c_str());
    if (!language_.empty()) accesskit_node_set_language(root, language_.c_str());
    accesskit_tree_update_push_node(update, kRootId, root);
    return update;
  }
  for (const Node& n : published_) accesskit_tree_update_push_node(update, n.id, serialize_node(n));
  return update;
}

accesskit_tree_update* Bridge::build_full_tree() {
  std::lock_guard<std::mutex> lock(mu_);
  builds_.fetch_add(1, std::memory_order_release);
  return build_full_tree_locked();
}

accesskit_tree_update* Bridge::build_update() {
  std::lock_guard<std::mutex> lock(mu_);
  if (!adapter_needs_full_ && adapter_gen_ == published_gen_) {
    return accesskit_tree_update_with_capacity_and_focus(
        0, published_focus_ != 0 ? published_focus_ : kRootId);
  }
  if (!adapter_needs_full_ && adapter_gen_ == diff_from_gen_ && diff_to_gen_ == published_gen_) {
    adapter_gen_ = published_gen_;
    accesskit_tree_update* update = accesskit_tree_update_with_capacity_and_focus(
        diff_indices_.size(), published_focus_ != 0 ? published_focus_ : kRootId);
    for (const size_t idx : diff_indices_) {
      const Node& n = published_[idx];
      accesskit_tree_update_push_node(update, n.id, serialize_node(n));
    }
    return update;
  }
  return build_full_tree_locked();
}

void Bridge::on_deactivate() {
  std::lock_guard<std::mutex> lock(mu_);
  adapter_needs_full_ = true;
}

void Bridge::on_action(const accesskit_action_request& request) {
  Incoming in{request.target_node, static_cast<int>(request.action), {}};
  if (in.action == ACCESSKIT_ACTION_SET_VALUE) {
    // Text only: a numeric SetValue (AT-SPI Value) has no taker yet.
    if (!request.data.has_value || request.data.value.tag != ACCESSKIT_ACTION_DATA_VALUE || request.data.value.value == nullptr)
      return;
    in.value = request.data.value.value;
  } else if (in.action != ACCESSKIT_ACTION_CLICK && in.action != ACCESSKIT_ACTION_FOCUS) {
    return;
  }
  {
    std::lock_guard<std::mutex> lock(mu_);
    incoming_.push_back(std::move(in));
    has_incoming_.store(true, std::memory_order_release);
  }
  if (event_type_ == 0) return;
  SDL_Event e;
  SDL_zero(e);
  e.type = event_type_;
  SDL_PushEvent(&e);  // wakes the UI thread; the next begin_frame() hands the action out
}

bool Bridge::handle_event(const SDL_Event& e) { return event_type_ != 0 && e.type == event_type_; }

bool Bridge::take_set_value(uint64_t id, std::string* value) {
  const auto it = pending_values_.find(id);
  if (it == pending_values_.end()) return false;
  *value = std::move(it->second);
  pending_values_.erase(it);
  return true;
}

uint64_t Bridge::id_of(std::string_view key) {
  uint64_t h = kFnvOffset;
  for (const char c : key) {
    h ^= static_cast<unsigned char>(c);
    h *= kFnvPrime;
  }
  if (h == 0 || h == kRootId) h |= 2;
  return h;
}

}  // namespace imgui_accesskit
