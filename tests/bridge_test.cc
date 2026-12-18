// Bridge frame protocol without an AccessKit adapter (no D-Bus): rects, ids, relation filtering and
// the AccessKit tree built from a published frame.
#include "imgui_accesskit/bridge.h"

#include <cstdlib>
#include <set>
#include <string>

#include <accesskit.h>
#include <gtest/gtest.h>

namespace imgui_accesskit {
namespace {

const Node* find(const Bridge& b, const std::string& key) {
  for (const Node& n : b.last_frame())
    if (n.key == key) return &n;
  return nullptr;
}

std::string debug_string(const accesskit_tree_update* update) {
  char* s = accesskit_tree_update_debug(update);
  std::string out = s != nullptr ? s : "";
  accesskit_string_free(s);
  return out;
}

TEST(A11yBridge, RootCoversWindowInPhysicalPixels) {
  Bridge b;
  b.begin_frame(2, 800, 600);
  b.end_frame(false);
  ASSERT_EQ(b.last_frame().size(), 1u);
  const Node& root = b.last_frame()[0];
  EXPECT_EQ(root.id, 1u);
  EXPECT_EQ(root.role, Role::kWindow);
  EXPECT_FLOAT_EQ(root.x1, 1600);
  EXPECT_FLOAT_EQ(root.y1, 1200);
}

TEST(A11yBridge, ContainerRectCoversChildren) {
  Bridge b;
  b.begin_frame(2, 800, 600);
  b.push(Bridge::id_of("outer"), Role::kGroup, "outer", "Outer");
  b.push(Bridge::id_of("inner"), Role::kToolbar, "inner", "Inner");
  b.set_rect(b.add(Bridge::id_of("a"), Role::kButton, "a", "A", Bridge::kClick), 10, 10, 20, 20);
  b.set_rect(b.add(Bridge::id_of("b"), Role::kButton, "b", "B", Bridge::kClick), 30, 5, 40, 15);
  b.add(Bridge::id_of("empty"), Role::kLabel, "empty", "No rect");  // ignored by the union
  b.pop();
  b.set_rect(b.add(Bridge::id_of("c"), Role::kLabel, "c", "C"), 0, 50, 5, 60);
  b.pop();
  Node& fixed = b.push(Bridge::id_of("fixed"), Role::kGroup, "fixed", "Fixed");
  b.set_rect(fixed, 100, 100, 200, 200);  // an explicit rect wins over the children's union
  b.set_rect(b.add(Bridge::id_of("d"), Role::kLabel, "d", "D"), 0, 0, 1, 1);
  b.pop();
  b.end_frame(false);

  const Node* inner = find(b, "inner");
  ASSERT_NE(inner, nullptr);
  EXPECT_FLOAT_EQ(inner->x0, 20);
  EXPECT_FLOAT_EQ(inner->y0, 10);
  EXPECT_FLOAT_EQ(inner->x1, 80);
  EXPECT_FLOAT_EQ(inner->y1, 40);
  const Node* outer = find(b, "outer");
  ASSERT_NE(outer, nullptr);
  EXPECT_FLOAT_EQ(outer->x0, 0);
  EXPECT_FLOAT_EQ(outer->y0, 10);
  EXPECT_FLOAT_EQ(outer->x1, 80);
  EXPECT_FLOAT_EQ(outer->y1, 120);
  ASSERT_EQ(outer->children.size(), 2u);
  const Node* fx = find(b, "fixed");
  ASSERT_NE(fx, nullptr);
  EXPECT_FLOAT_EQ(fx->x0, 200);
  EXPECT_FLOAT_EQ(fx->y1, 400);
  EXPECT_EQ(b.last_frame()[0].children.size(), 2u);
  EXPECT_EQ(b.duplicate_ids(), 0);
}

TEST(A11yBridge, DuplicateKeyGetsDerivedUniqueId) {
  Bridge b;
  b.begin_frame(1, 100, 100);
  const uint64_t id = Bridge::id_of("row");
  const uint64_t first = b.add(id, Role::kRow, "row", "Row 1").id;
  const uint64_t second = b.add(id, Role::kRow, "row", "Row 2").id;
  b.end_frame(false);
  EXPECT_EQ(first, id);
  EXPECT_NE(second, id);
  EXPECT_NE(second, 0u);
  EXPECT_NE(second, 1u);
  EXPECT_EQ(b.duplicate_ids(), 1);
  const std::vector<uint64_t>& kids = b.last_frame()[0].children;
  EXPECT_EQ(std::set<uint64_t>(kids.begin(), kids.end()).size(), kids.size());
}

TEST(A11yBridge, IdOfIsStableAndNeverZeroOrRoot) {
  EXPECT_EQ(Bridge::id_of("message_list"), Bridge::id_of("message_list"));
  EXPECT_NE(Bridge::id_of("message_list"), Bridge::id_of("folder_tree"));
  std::set<uint64_t> seen;
  for (int i = 0; i < 10000; ++i) {
    const uint64_t id = Bridge::id_of("row/" + std::to_string(i));
    EXPECT_GT(id, 1u);
    seen.insert(id);
  }
  EXPECT_EQ(seen.size(), 10000u);
  EXPECT_GT(Bridge::id_of(""), 1u);
}

TEST(A11yBridge, DanglingRelationsAreDropped) {
  Bridge b;
  b.begin_frame(1, 100, 100);
  const uint64_t popup = Bridge::id_of("popup");
  const uint64_t missing = Bridge::id_of("closed_popup");
  Node& search = b.add(Bridge::id_of("search"), Role::kSearchInput, "search", "Search");
  search.controls = {popup, missing};
  search.described_by = {missing};
  search.labelled_by = {1};
  search.active_descendant = missing;
  b.add(popup, Role::kList, "popup", "Suggestions");
  b.end_frame(false);
  const Node* s = find(b, "search");
  ASSERT_NE(s, nullptr);
  EXPECT_EQ(s->controls, std::vector<uint64_t>{popup});
  EXPECT_TRUE(s->described_by.empty());
  EXPECT_EQ(s->labelled_by, std::vector<uint64_t>{1});
  EXPECT_EQ(s->active_descendant, 0u);
}

TEST(A11yBridge, BuildsAccessKitTreeForNestedFrame) {
  Bridge b;
  // Before the first frame: a root-only tree.
  accesskit_tree_update* empty = b.build_full_tree();
  ASSERT_NE(empty, nullptr);
  accesskit_tree_update_free(empty);

  b.begin_frame(1, 1280, 800);
  b.push(Bridge::id_of("tree"), Role::kTree, "tree", "Folders");
  Node& inbox = b.add(Bridge::id_of("inbox"), Role::kTreeItem, "inbox", "Inbox", Bridge::kClick | Bridge::kFocus);
  inbox.level = 1;
  inbox.expanded = 1;
  inbox.selected = 1;
  inbox.description = "12 unread";
  b.pop();
  b.push(Bridge::id_of("list"), Role::kTable, "list", "Messages").row_count = 2;
  Node& row = b.push(Bridge::id_of("row0"), Role::kRow, "row0", "Unread, Ann, Hello");
  row.row_index = 0;
  row.controls = {Bridge::id_of("reader"), Bridge::id_of("gone")};
  b.add(Bridge::id_of("cell0"), Role::kCell, "cell0", "Ann");
  b.pop();
  b.pop();
  Node& split = b.add(Bridge::id_of("split"), Role::kSplitter, "split", "Folder pane width");
  split.numeric = 240;
  split.numeric_min = 120;
  split.numeric_max = 480;
  split.orientation = 2;
  Node& more = b.add(Bridge::id_of("more"), Role::kButton, "more", "More options", Bridge::kClick);
  more.has_popup = 1;
  more.toggled = 0;
  b.add(Bridge::id_of("reader"), Role::kDocument, "reader", "Message content (from the sender)");
  Node& alert = b.add(Bridge::id_of("alert"), Role::kAlert, "alert", "Warning");
  alert.live = 2;
  alert.labelled_by = {Bridge::id_of("alert")};
  Node& h = b.add(Bridge::id_of("subject"), Role::kHeading, "subject", "Hello");
  h.level = 1;
  b.focus(Bridge::id_of("not_in_frame"));  // falls back to the root
  b.end_frame(true);
  EXPECT_EQ(b.duplicate_ids(), 0);

  accesskit_tree_update* update = b.build_full_tree();
  ASSERT_NE(update, nullptr);
  const std::string dump = debug_string(update);
  accesskit_tree_update_free(update);
  // Levels reach AccessKit zero-based.
  EXPECT_NE(dump.find("role: Heading, label: \"Hello\", level: 0"), std::string::npos) << dump;
  EXPECT_NE(dump.find("actions: [Click, Focus], label: \"Inbox\", description: \"12 unread\", level: 0, is_expanded: true"), std::string::npos) << dump;
  EXPECT_NE(dump.find("row_index: 0"), std::string::npos) << dump;
  EXPECT_NE(dump.find("row_count: 2"), std::string::npos) << dump;
  // Only the relation whose target is in the frame survives.
  EXPECT_NE(dump.find("controls: [#" + std::to_string(Bridge::id_of("reader")) + "]"), std::string::npos) << dump;
  EXPECT_EQ(dump.find(std::to_string(Bridge::id_of("gone"))), std::string::npos) << dump;
  EXPECT_NE(dump.find("focus: #1 }"), std::string::npos) << dump;
}

TEST(A11yBridge, TextSelectionNamesTextRunsBelowItsNode) {
  Bridge b;
  b.begin_frame(1, 400, 300);
  const uint64_t line0 = Bridge::id_of("doc.p0.l0");
  const uint64_t line1 = Bridge::id_of("doc.p0.l1");
  b.push(Bridge::id_of("doc"), Role::kDocument, "doc", "Message content (from the sender)");
  b.push(Bridge::id_of("doc.p0"), Role::kParagraph, "doc.p0", "Hi\nthere");
  Node& r0 = b.add(line0, Role::kTextRun, "doc.p0.l0", "");
  r0.value = "Hi\n";
  r0.character_lengths = {1, 1, 1};
  Node& r1 = b.add(line1, Role::kTextRun, "doc.p0.l1", "");
  r1.value = "there";
  r1.character_lengths = {1, 1, 1, 1, 1};
  b.pop();
  Node& doc = b.top();
  doc.selection_anchor = {line0, 1};
  doc.selection_focus = {line1, 3};
  b.pop();
  // Invalid: a run outside the node, a non-TextRun target, a run missing from the frame.
  Node& other = b.add(Bridge::id_of("other"), Role::kDocument, "other", "Other");
  other.selection_anchor = {line0, 0};
  other.selection_focus = {line0, 2};
  Node& label = b.push(Bridge::id_of("label"), Role::kLabel, "label", "Label");
  label.selection_anchor = {Bridge::id_of("label"), 0};
  label.selection_focus = {Bridge::id_of("gone"), 0};
  b.pop();
  b.end_frame(false);
  const Node* d = find(b, "doc");
  ASSERT_NE(d, nullptr);
  EXPECT_EQ(d->selection_anchor, (TextPosition{line0, 1}));
  EXPECT_EQ(d->selection_focus, (TextPosition{line1, 3}));
  EXPECT_EQ(find(b, "other")->selection_anchor.node, 0u);
  EXPECT_EQ(find(b, "label")->selection_focus.node, 0u);

  accesskit_tree_update* update = b.build_full_tree();
  ASSERT_NE(update, nullptr);
  const std::string dump = debug_string(update);
  accesskit_tree_update_free(update);
  EXPECT_NE(dump.find("TextRun"), std::string::npos) << dump;
  EXPECT_NE(dump.find("character_lengths: [1, 1, 1, 1, 1]"), std::string::npos) << dump;
  EXPECT_NE(dump.find("character_index: 3"), std::string::npos) << dump;
}

TEST(A11yBridge, EmptyTextRunKeepsAnEmptyValue) {
  Bridge b;
  b.begin_frame(1, 100, 100);
  b.push(Bridge::id_of("doc"), Role::kDocument, "doc", "Doc");
  b.add(Bridge::id_of("doc.empty"), Role::kTextRun, "doc.empty", "");
  b.pop();
  b.end_frame(false);
  accesskit_tree_update* update = b.build_full_tree();
  ASSERT_NE(update, nullptr);
  const std::string dump = debug_string(update);
  accesskit_tree_update_free(update);
  EXPECT_NE(dump.find("role: TextRun, value: \"\""), std::string::npos) << dump;
}

TEST(A11yBridge, IgnoresForeignEvents) {
  Bridge b;
  SDL_Event e;
  SDL_zero(e);
  e.type = SDL_EVENT_WINDOW_FOCUS_GAINED;
  EXPECT_FALSE(b.handle_event(e));
  EXPECT_FALSE(b.take_click(1));
}

TEST(A11yBridge, FormRolesInvalidStateAndLanguage) {
  Bridge b;
  b.begin_frame(1, 800, 600);
  b.add(Bridge::id_of("cb"), Role::kCheckBox, "cb", "Remember me").checked = 1;
  b.add(Bridge::id_of("rb"), Role::kRadioButton, "rb", "Plain text").checked = 0;
  b.add(Bridge::id_of("combo"), Role::kComboBox, "combo", "From").has_popup = 2;
  b.add(Bridge::id_of("side"), Role::kComplementary, "side", "Details");
  b.add(Bridge::id_of("note"), Role::kNote, "note", "Replies go to bob");
  Node& to = b.add(Bridge::id_of("to"), Role::kTextInput, "to", "To");
  to.invalid = true;
  to.description = "Not an email address";
  b.add(Bridge::id_of("p"), Role::kParagraph, "p", "Bonjour").language = "fr";
  b.end_frame(true);
  accesskit_tree_update* update = b.build_full_tree();
  ASSERT_NE(update, nullptr);
  const std::string dump = debug_string(update);
  accesskit_tree_update_free(update);
  for (const char* want : {"role: CheckBox", "role: RadioButton", "role: ComboBox", "role: Complementary", "role: Note",
                           "invalid: True", "language: \"fr\""})
    EXPECT_NE(dump.find(want), std::string::npos) << want << "\n" << dump;
}

// AT actions arrive on AccessKit's thread and reach take_*() from the next begin_frame(), once each. A text SetValue
// (AT-SPI EditableText.SetTextContents) carries its string, the latest one winning; a numeric SetValue and actions
// without a taker are dropped. A kSetValue node offers AccessKit's SetValue action.
TEST(A11yBridge, ActionsAndTextSetValueReachTheNextFrame) {
  Bridge b;
  const uint64_t field = Bridge::id_of("to");
  auto request = [](uint64_t node, accesskit_action action) {
    accesskit_action_request r{};
    r.action = action;
    r.target_node = node;
    return r;
  };
  std::string first = "ann@example.com", second = "bob@example.com";
  accesskit_action_request set = request(field, ACCESSKIT_ACTION_SET_VALUE);
  set.data.has_value = true;
  set.data.value.tag = ACCESSKIT_ACTION_DATA_VALUE;
  set.data.value.value = first.data();
  b.on_action(set);
  set.data.value.value = second.data();
  b.on_action(set);
  accesskit_action_request numeric = request(Bridge::id_of("split"), ACCESSKIT_ACTION_SET_VALUE);
  numeric.data.has_value = true;
  numeric.data.value.tag = ACCESSKIT_ACTION_DATA_NUMERIC_VALUE;
  numeric.data.value.numeric_value = 3;
  b.on_action(numeric);
  b.on_action(request(field, ACCESSKIT_ACTION_FOCUS));
  b.on_action(request(field, ACCESSKIT_ACTION_SCROLL_INTO_VIEW));
  std::string v;
  EXPECT_FALSE(b.take_set_value(field, &v));  // handed out by the next frame, on the UI thread
  EXPECT_FALSE(b.take_focus(field));
  b.begin_frame(1, 800, 600);
  EXPECT_TRUE(b.take_set_value(field, &v));
  EXPECT_EQ(v, "bob@example.com");
  EXPECT_FALSE(b.take_set_value(field, &v));
  EXPECT_FALSE(b.take_set_value(Bridge::id_of("split"), &v));
  EXPECT_TRUE(b.take_focus(field));
  EXPECT_FALSE(b.take_click(field));
  b.add(field, Role::kTextInput, "to", "To", Bridge::kFocus | Bridge::kSetValue);
  b.end_frame(true);
  accesskit_tree_update* update = b.build_full_tree();
  ASSERT_NE(update, nullptr);
  const std::string dump = debug_string(update);
  accesskit_tree_update_free(update);
  EXPECT_NE(dump.find("actions: [Focus, SetValue], label: \"To\""), std::string::npos) << dump;
}

TEST(A11yBridge, IncrementalUpdateEmitsOnlyChangedNodesAndFallsBackWhenUnsynced) {
  Bridge b;
  const uint64_t list_id = Bridge::id_of("list");
  const uint64_t a_id = Bridge::id_of("row.a");
  const uint64_t b_id = Bridge::id_of("row.b");
  const uint64_t c_id = Bridge::id_of("row.c");

  auto emit_frame = [&](const std::string& label_a, const std::string& label_b, bool include_c,
                        uint64_t focused_id, bool swap_ab = false) {
    b.begin_frame(1, 800, 600);
    b.push(list_id, Role::kList, "list", "Items");
    if (!swap_ab) {
      b.add(a_id, Role::kListItem, "row.a", label_a, Bridge::kClick);
      b.add(b_id, Role::kListItem, "row.b", label_b, Bridge::kClick);
    } else {
      b.add(b_id, Role::kListItem, "row.b", label_b, Bridge::kClick);
      b.add(a_id, Role::kListItem, "row.a", label_a, Bridge::kClick);
    }
    if (include_c) b.add(c_id, Role::kListItem, "row.c", "Charlie", Bridge::kClick);
    b.pop();
    b.focus(focused_id);
    b.end_frame(true);
  };

  // Frame 1 + initial activation (full tree).
  emit_frame("Alpha", "Bravo", false, a_id);
  accesskit_tree_update* full = b.build_full_tree();
  const std::string full_dump = debug_string(full);
  accesskit_tree_update_free(full);
  EXPECT_NE(full_dump.find("tree: Some("), std::string::npos) << full_dump;
  EXPECT_NE(full_dump.find("label: \"Alpha\""), std::string::npos) << full_dump;
  EXPECT_NE(full_dump.find("label: \"Bravo\""), std::string::npos) << full_dump;

  // Identical frame: no changes, so build_update() emits an empty no-op update.
  emit_frame("Alpha", "Bravo", false, a_id);
  accesskit_tree_update* noop = b.build_update();
  const std::string noop_dump = debug_string(noop);
  accesskit_tree_update_free(noop);
  EXPECT_NE(noop_dump.find("nodes: []"), std::string::npos) << noop_dump;
  EXPECT_NE(noop_dump.find("tree: None"), std::string::npos) << noop_dump;

  // Single-node modification: only row.b is emitted (no tree info, no row.a, no list).
  emit_frame("Alpha", "Bravo edited", false, a_id);
  accesskit_tree_update* inc = b.build_update();
  const std::string inc_dump = debug_string(inc);
  accesskit_tree_update_free(inc);
  EXPECT_NE(inc_dump.find("tree: None"), std::string::npos) << inc_dump;
  EXPECT_NE(inc_dump.find("label: \"Bravo edited\""), std::string::npos) << inc_dump;
  EXPECT_EQ(inc_dump.find("label: \"Alpha\""), std::string::npos) << inc_dump;
  EXPECT_EQ(inc_dump.find("label: \"Items\""), std::string::npos) << inc_dump;

  // Focus-only change: 0 nodes emitted, updated focus.
  emit_frame("Alpha", "Bravo edited", false, b_id);
  accesskit_tree_update* focus_only = b.build_update();
  const std::string focus_dump = debug_string(focus_only);
  accesskit_tree_update_free(focus_only);
  EXPECT_NE(focus_dump.find("nodes: []"), std::string::npos) << focus_dump;
  EXPECT_NE(focus_dump.find("focus: #" + std::to_string(b_id)), std::string::npos) << focus_dump;

  // Structural insertion: list + new child c emitted, unchanged a & b omitted.
  emit_frame("Alpha", "Bravo edited", true, b_id);
  accesskit_tree_update* added = b.build_update();
  const std::string added_dump = debug_string(added);
  accesskit_tree_update_free(added);
  EXPECT_NE(added_dump.find("tree: None"), std::string::npos) << added_dump;
  EXPECT_NE(added_dump.find("label: \"Items\""), std::string::npos) << added_dump;
  EXPECT_NE(added_dump.find("label: \"Charlie\""), std::string::npos) << added_dump;
  EXPECT_EQ(added_dump.find("label: \"Alpha\""), std::string::npos) << added_dump;
  EXPECT_EQ(added_dump.find("label: \"Bravo edited\""), std::string::npos) << added_dump;

  // Structural removal: list emitted with updated children, unchanged a & b omitted.
  emit_frame("Alpha", "Bravo edited", false, b_id);
  accesskit_tree_update* removed = b.build_update();
  const std::string removed_dump = debug_string(removed);
  accesskit_tree_update_free(removed);
  EXPECT_NE(removed_dump.find("tree: None"), std::string::npos) << removed_dump;
  EXPECT_NE(removed_dump.find("label: \"Items\""), std::string::npos) << removed_dump;
  EXPECT_EQ(removed_dump.find("label: \"Alpha\""), std::string::npos) << removed_dump;

  // Child reorder: list emitted, unchanged a & b omitted.
  emit_frame("Alpha", "Bravo edited", false, b_id, /*swap_ab=*/true);
  accesskit_tree_update* reordered = b.build_update();
  const std::string reorder_dump = debug_string(reordered);
  accesskit_tree_update_free(reordered);
  EXPECT_NE(reorder_dump.find("tree: None"), std::string::npos) << reorder_dump;
  EXPECT_NE(reorder_dump.find("label: \"Items\""), std::string::npos) << reorder_dump;
  EXPECT_EQ(reorder_dump.find("label: \"Alpha\""), std::string::npos) << reorder_dump;

  // Deactivation forces full tree on next build_update().
  b.on_deactivate();
  emit_frame("Alpha 2", "Bravo edited", false, b_id, /*swap_ab=*/true);
  accesskit_tree_update* after_deact = b.build_update();
  const std::string deact_dump = debug_string(after_deact);
  accesskit_tree_update_free(after_deact);
  EXPECT_NE(deact_dump.find("tree: Some("), std::string::npos) << deact_dump;
  EXPECT_NE(deact_dump.find("label: \"Alpha 2\""), std::string::npos) << deact_dump;
  EXPECT_NE(deact_dump.find("label: \"Bravo edited\""), std::string::npos) << deact_dump;

  // Skipped update across two changed frames falls back to full tree.
  emit_frame("Alpha 3", "Bravo edited", false, b_id, /*swap_ab=*/true);
  emit_frame("Alpha 4", "Bravo edited", false, b_id, /*swap_ab=*/true);
  accesskit_tree_update* fallback = b.build_update();
  const std::string fallback_dump = debug_string(fallback);
  accesskit_tree_update_free(fallback);
  EXPECT_NE(fallback_dump.find("tree: Some("), std::string::npos) << fallback_dump;
  EXPECT_NE(fallback_dump.find("label: \"Alpha 4\""), std::string::npos) << fallback_dump;
  EXPECT_NE(fallback_dump.find("label: \"Bravo edited\""), std::string::npos) << fallback_dump;
}

TEST(A11yBridge, EveryFieldChangeEmitsUpdateAndRecycledNodesResetCleanly) {
  Bridge b;
  const uint64_t doc_id = Bridge::id_of("doc");
  const uint64_t run_id = Bridge::id_of("doc.run");
  const uint64_t target_id = Bridge::id_of("target");
  const uint64_t aux_id = Bridge::id_of("aux");

  auto frame_with = [&](auto mutate_target) {
    b.begin_frame(1, 640, 480);
    b.push(doc_id, Role::kDocument, "doc", "Doc");
    Node& r = b.add(run_id, Role::kTextRun, "doc.run", "");
    r.value = "hi";
    r.character_lengths = {1, 1};
    Node& t = b.add(target_id, Role::kTextInput, "target", "Input", Bridge::kFocus);
    mutate_target(t, b);
    b.add(aux_id, Role::kLabel, "aux", "Aux");
    b.pop();
    b.end_frame(true);
  };

  // Baseline frame + sync.
  frame_with([](Node&, Bridge&) {});
  accesskit_tree_update_free(b.build_full_tree());

  auto expect_emits = [&](const char* name, auto mutate) {
    frame_with(mutate);
    accesskit_tree_update* u = b.build_update();
    const std::string dump = debug_string(u);
    accesskit_tree_update_free(u);
    EXPECT_EQ(dump.find("nodes: []"), std::string::npos) << "field change missed: " << name << "\n" << dump;
    // Reverting to baseline must also emit an update and bring us back to baseline.
    frame_with([](Node&, Bridge&) {});
    accesskit_tree_update* back = b.build_update();
    const std::string back_dump = debug_string(back);
    accesskit_tree_update_free(back);
    EXPECT_EQ(back_dump.find("nodes: []"), std::string::npos) << "revert missed: " << name << "\n" << back_dump;
  };

  expect_emits("role", [](Node& n, Bridge&) { n.role = Role::kButton; });
  expect_emits("label", [](Node& n, Bridge&) { n.label = "Changed"; });
  expect_emits("description", [](Node& n, Bridge&) { n.description = "Help"; });
  expect_emits("value", [](Node& n, Bridge&) { n.value = "abc"; });
  expect_emits("url", [](Node& n, Bridge&) { n.url = "https://example.com"; });
  expect_emits("language", [](Node& n, Bridge&) { n.language = "de"; });
  expect_emits("bounds", [](Node& n, Bridge& br) { br.set_rect(n, 1, 2, 30, 40); });
  expect_emits("selected", [](Node& n, Bridge&) { n.selected = 1; });
  expect_emits("expanded", [](Node& n, Bridge&) { n.expanded = 0; });
  expect_emits("toggled", [](Node& n, Bridge&) { n.toggled = 1; });
  expect_emits("checked", [](Node& n, Bridge&) { n.checked = 1; });
  expect_emits("live", [](Node& n, Bridge&) { n.live = 1; });
  expect_emits("level", [](Node& n, Bridge&) { n.level = 2; });
  expect_emits("has_popup", [](Node& n, Bridge&) { n.has_popup = 1; });
  expect_emits("orientation", [](Node& n, Bridge&) { n.orientation = 2; });
  expect_emits("modal", [](Node& n, Bridge&) { n.modal = true; });
  expect_emits("disabled", [](Node& n, Bridge&) { n.disabled = true; });
  expect_emits("invalid", [](Node& n, Bridge&) { n.invalid = true; });
  expect_emits("actions", [](Node& n, Bridge&) { n.actions |= Bridge::kSetValue; });
  expect_emits("numeric", [](Node& n, Bridge&) { n.numeric = 5; });
  expect_emits("numeric_min", [](Node& n, Bridge&) { n.numeric_min = 1; });
  expect_emits("numeric_max", [](Node& n, Bridge&) { n.numeric_max = 10; });
  expect_emits("row_index", [](Node& n, Bridge&) { n.row_index = 3; });
  expect_emits("row_count", [](Node& n, Bridge&) { n.row_count = 9; });
  expect_emits("active_descendant", [&](Node& n, Bridge&) { n.active_descendant = aux_id; });
  expect_emits("character_lengths", [](Node& n, Bridge&) { n.character_lengths = {1, 2}; });
  expect_emits("controls", [&](Node& n, Bridge&) { n.controls = {aux_id}; });
  expect_emits("described_by", [&](Node& n, Bridge&) { n.described_by = {aux_id}; });
  expect_emits("labelled_by", [&](Node& n, Bridge&) { n.labelled_by = {aux_id}; });

  // Verify recycled Node slots reset every single field to defaults.
  b.begin_frame(1, 640, 480);
  Node& dirty = b.add(target_id, Role::kButton, "dirty", "Dirty", Bridge::kClick | Bridge::kFocus);
  dirty.description = "desc";
  dirty.value = "val";
  dirty.url = "https://example.com";
  dirty.language = "fr";
  b.set_rect(dirty, 5, 6, 50, 60);
  dirty.selected = 1;
  dirty.expanded = 1;
  dirty.toggled = 1;
  dirty.checked = 1;
  dirty.live = 2;
  dirty.level = 3;
  dirty.has_popup = 2;
  dirty.orientation = 1;
  dirty.modal = true;
  dirty.disabled = true;
  dirty.invalid = true;
  dirty.numeric = 42;
  dirty.numeric_min = 0;
  dirty.numeric_max = 100;
  dirty.row_index = 7;
  dirty.row_count = 20;
  dirty.active_descendant = target_id;
  dirty.character_lengths = {1, 2, 3};
  dirty.controls = {target_id};
  dirty.described_by = {target_id};
  dirty.labelled_by = {target_id};
  b.end_frame(true);

  // Two frames so the dirty node rotates back into nodes_ and is recycled in place.
  for (int f = 0; f < 2; ++f) {
    b.begin_frame(1, 640, 480);
    b.add(aux_id, Role::kLabel, "clean", "Clean");
    b.end_frame(true);
  }
  Node expected;
  expected.id = aux_id;
  expected.role = Role::kLabel;
  expected.key = "clean";
  expected.label = "Clean";
  const Node* actual = find(b, "clean");
  ASSERT_NE(actual, nullptr);
  EXPECT_EQ(*actual, expected);
}

TEST(A11yBridge, ShrinkAndGrowManyNodesAcrossFrames) {
  Bridge b;
  auto run_size = [&](int count) {
    b.begin_frame(1, 1000, 800);
    b.push(Bridge::id_of("table"), Role::kTable, "table", "Rows").row_count = count;
    for (int i = 0; i < count; ++i) {
      const std::string key = "row." + std::to_string(i);
      Node& row = b.add(Bridge::id_of(key), Role::kRow, key, "Row " + std::to_string(i), Bridge::kClick);
      b.set_rect(row, 0, float(i * 20), 300, float((i + 1) * 20));
    }
    b.pop();
    b.end_frame(true);
  };

  run_size(150);
  ASSERT_EQ(b.last_frame().size(), 152u);  // root + table + 150 rows
  const Node* tbl = find(b, "table");
  ASSERT_NE(tbl, nullptr);
  EXPECT_FLOAT_EQ(tbl->y0, 0.0f);
  EXPECT_FLOAT_EQ(tbl->y1, 3000.0f);
  accesskit_tree_update_free(b.build_full_tree());

  run_size(10);
  ASSERT_EQ(b.last_frame().size(), 12u);
  tbl = find(b, "table");
  ASSERT_NE(tbl, nullptr);
  EXPECT_FLOAT_EQ(tbl->y1, 200.0f);
  accesskit_tree_update_free(b.build_update());

  run_size(150);
  ASSERT_EQ(b.last_frame().size(), 152u);
  EXPECT_EQ(b.duplicate_ids(), 0);
  accesskit_tree_update_free(b.build_update());
}

}  // namespace
}  // namespace imgui_accesskit
