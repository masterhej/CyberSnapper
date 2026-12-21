#include "gui/views/Views.h"

#include "core/PlatformUtil.h"

#include <nuski/ui/desktop_controls.h>
#include <nuski/ui/scroll_area.h>
#include <nuski/ui/text_controls.h>
#include <nuski/window/window.h>

#include <algorithm>
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace CyberSnapper::Gui {

namespace {

struct TargetEntry {
  std::string id;
  bool enabled = true;
  std::string label;
  std::string url;
};

std::vector<TargetEntry> targetLines(std::string_view text) {
  std::vector<TargetEntry> out;
  for (const auto &line : Platform::splitLines(text)) {
    auto url = Platform::trim(line);
    if (!url.empty() && url.front() != '#') out.push_back({"", true, "", std::move(url)});
  }
  return out;
}

std::string csvField(const std::string &value) {
  return "\"" + Platform::replaceAll(value, "\"", "\"\"") + "\"";
}

// Consume a logical record, retaining newlines and doubled quotes inside fields.
bool readCsvRecord(std::string_view &input, std::vector<std::string> &fields) {
  fields.clear();
  for (;;) {
    std::string field;
    if (input.starts_with('"')) {
      input.remove_prefix(1);
      for (;;) {
        const auto quote = input.find('"');
        if (quote == input.npos) return false;
        field.append(input.substr(0, quote));
        input.remove_prefix(quote + 1);
        if (!input.starts_with('"')) break;
        field += '"';
        input.remove_prefix(1);
      }
    } else {
      const auto end = input.find_first_of(",\r\n\"");
      field = input.substr(0, end);
      input.remove_prefix(field.size());
    }
    fields.push_back(std::move(field));
    if (input.empty()) return true;
    const char separator = input.front();
    input.remove_prefix(1);
    if (separator == '\r' && input.starts_with('\n')) input.remove_prefix(1);
    if (separator != ',') return separator == '\r' || separator == '\n';
  }
}

std::optional<std::vector<TargetEntry>> importedTargets(std::string_view bytes, bool csv) {
  if (bytes.starts_with("\xef\xbb\xbf")) bytes.remove_prefix(3);
  if (!csv) return targetLines(bytes);

  std::vector<TargetEntry> out;
  std::vector<std::string> fields;
  std::size_t url = bytes.npos, label = bytes.npos, enabled = bytes.npos;
  bool first = true;
  while (!bytes.empty()) {
    if (!readCsvRecord(bytes, fields)) return std::nullopt;
    if (fields.size() == 1 && Platform::trim(fields.front()).empty()) continue;
    if (first) {
      first = false;
      for (std::size_t i = 0; i < fields.size(); ++i) {
        const auto key = Platform::toLowerAscii(Platform::trim(fields[i]));
        if (key == "url" || key == "uri") url = i;
        if (key == "label" || key == "name" || key == "title") label = i;
        if (key == "enabled" || key == "use") enabled = i;
      }
      if (url != bytes.npos) continue;
    }
    if (url == bytes.npos) {
      // Legacy exports mix bare URLs with label,URL records.
      const auto firstCell = Platform::toLowerAscii(Platform::trim(fields.front()));
      const bool urlFirst = fields.size() == 1 || firstCell.starts_with("http://") ||
                            firstCell.starts_with("https://");
      out.push_back({"", true, fields.size() == 1 ? "" : fields[urlFirst ? 1 : 0],
                     Platform::trim(fields[urlFirst ? 0 : 1])});
      continue;
    }
    if (url >= fields.size()) return std::nullopt;
    const auto use = enabled < fields.size() ? Platform::toLowerAscii(Platform::trim(fields[enabled])) : "";
    out.push_back({"", use != "false" && use != "0" && use != "no",
                   label < fields.size() ? fields[label] : "", Platform::trim(fields[url])});
  }
  return out;
}

std::filesystem::path targetsUtf8Path(std::string_view text) {
  return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

} // namespace

struct TargetsView::Impl {
  explicit Impl(AppHost &host) : host(&host) {}

  AppHost *host;
  TargetsView *view = nullptr;
  nuski::ui::FlexBox *setList = nullptr;
  nuski::ui::LineEdit *name = nullptr;
  nuski::ui::TextEdit *description = nullptr;
  nuski::ui::FlexBox *rowsBox = nullptr;
  nuski::ui::Button *save = nullptr;
  nuski::ui::Button *revert = nullptr;
  nuski::ui::Button *remove = nullptr;
  nuski::ui::Button *add = nullptr;
  nuski::ui::Button *paste = nullptr;
  nuski::ui::Button *import = nullptr;
  nuski::ui::Button *exportButton = nullptr;
  nuski::ui::Button *moveUp = nullptr;
  nuski::ui::Button *moveDown = nullptr;
  nuski::ui::Button *removeRow = nullptr;
  std::vector<TargetEntry> entries;
  std::vector<nuski::ui::Button *> rowSelectors;
  std::vector<nuski::ui::Button *> setButtons;
  std::vector<JsonObj> sets;
  std::string currentId;
  std::string editorProject;
  std::size_t loadSeq = 0;
  std::size_t revision = 0;
  bool pendingLoad = false;
  int selectedRow = -1;
  bool loading = false;
  bool dirty = false;

  void markDirty() {
    if (!loading) {
      dirty = true;
      ++revision;
    }
    updateButtons();
  }

  void updateButtons() {
    const bool hasSet = !pendingLoad && !currentId.empty();
    name->states.enabled = description->states.enabled = !pendingLoad;
    for (auto *button : {add, paste, import, exportButton}) button->states.enabled = !pendingLoad;
    if (save) save->states.enabled = !pendingLoad && !Platform::trim(name ? name->text() : std::string{}).empty();
    if (revert) revert->states.enabled = hasSet;
    if (remove) remove->states.enabled = hasSet;
    updateRowToolbar();
  }

  void clearEditor(std::string requestedId = {}) {
    ++loadSeq;
    ++revision;
    loading = true;
    editorProject = host->state().projectId;
    currentId = std::move(requestedId);
    pendingLoad = !currentId.empty();
    entries.clear();
    selectedRow = -1;
    dirty = false;
    if (name) name->setText({});
    if (description) description->setText({});
    rebuildRows();
    loading = false;
    updateButtons();
  }

  void addEntries(const std::vector<TargetEntry> &targets) {
    std::set<std::string> existing;
    for (const auto &entry : entries) existing.insert(Platform::trim(entry.url));
    int addedCount = 0;
    for (const auto &entry : targets) {
      if (entry.url.empty() || !existing.insert(entry.url).second) continue;
      entries.push_back(entry);
      ++addedCount;
    }
    if (addedCount > 0) {
      selectedRow = static_cast<int>(entries.size()) - 1;
      rebuildRows();
      markDirty();
      host->setStatusMessage("Added " + std::to_string(addedCount) + " URL(s)");
    } else {
      host->setStatusMessage("No new URLs to add");
    }
  }

  void updateRowToolbar() {
    for (std::size_t i = 0; i < rowSelectors.size(); ++i)
      rowSelectors[i]->states.selected = static_cast<int>(i) == selectedRow;
    const bool hasRows = !entries.empty();
    if (moveUp) moveUp->states.enabled = selectedRow > 0 && selectedRow < static_cast<int>(entries.size());
    if (moveDown) moveDown->states.enabled = selectedRow >= 0 && selectedRow + 1 < static_cast<int>(entries.size());
    if (removeRow) removeRow->states.enabled = hasRows && selectedRow >= 0 && selectedRow < static_cast<int>(entries.size());
  }

  void moveSelected(int direction) {
    const int target = selectedRow + direction;
    if (selectedRow < 0 || target < 0 || target >= static_cast<int>(entries.size()) ||
        selectedRow >= static_cast<int>(entries.size())) return;
    std::swap(entries[static_cast<std::size_t>(selectedRow)], entries[static_cast<std::size_t>(target)]);
    selectedRow = target;
    rebuildRows();
    markDirty();
  }

  void removeSelected() {
    if (selectedRow < 0 || selectedRow >= static_cast<int>(entries.size())) return;
    entries.erase(entries.begin() + selectedRow);
    if (selectedRow >= static_cast<int>(entries.size())) selectedRow = static_cast<int>(entries.size()) - 1;
    rebuildRows();
    markDirty();
  }

  void rebuildRows() {
    if (!rowsBox) return;
    for (const auto &child : rowsBox->children()) host->uiContext().destroyLater(*child);
    rowSelectors.clear();
    const nuski::WeakRef<TargetsView> weak(*view);
    for (std::size_t i = 0; i < entries.size(); ++i) {
      auto &row = rowsBox->emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 6.f);
      row.semanticId = "targets/row/" + std::to_string(i);
      row.align = nuski::ui::Align::Center;
      row.flexShrink = 0.f;
      auto &select = row.emplace<nuski::ui::Button>(std::to_string(i + 1), nuski::ui::ButtonVariant::Ghost);
      select.semanticId = row.semanticId + "/select";
      select.tooltip = "Select target";
      select.flexShrink = 0.f;
      select.keep(select.clicked.connect(weak, [i](TargetsView &self) {
        self.m_impl->selectedRow = static_cast<int>(i);
        self.m_impl->updateRowToolbar();
        self.m_impl->host->requestRepaint();
      }));
      auto &use = row.emplace<nuski::ui::CheckBox>("Use", entries[i].enabled);
      use.semanticId = "targets/row/" + std::to_string(i) + "/use";
      use.flexShrink = 0.f;
      auto &label = row.emplace<nuski::ui::LineEdit>(entries[i].label);
      label.semanticId = "targets/row/" + std::to_string(i) + "/label";
      label.placeholder = "Label (optional)";
      label.preferred.width = 145.f;
      auto &url = row.emplace<nuski::ui::LineEdit>(entries[i].url);
      url.semanticId = "targets/row/" + std::to_string(i) + "/url";
      url.placeholder = "https://example.com";
      url.flexGrow = 1.f;
      auto &up = row.emplace<nuski::ui::Button>("↑", nuski::ui::ButtonVariant::Ghost);
      up.accessibleName = "Move Up";
      up.semanticId = "targets/row/" + std::to_string(i) + "/moveUp";
      up.tooltip = "Move up";
      up.states.enabled = i > 0;
      auto &down = row.emplace<nuski::ui::Button>("↓", nuski::ui::ButtonVariant::Ghost);
      down.accessibleName = "Move Down";
      down.semanticId = "targets/row/" + std::to_string(i) + "/moveDown";
      down.tooltip = "Move down";
      down.states.enabled = i + 1 < entries.size();
      auto &removeButton = row.emplace<nuski::ui::Button>("×", nuski::ui::ButtonVariant::Ghost);
      removeButton.accessibleName = "Remove";
      removeButton.semanticId = "targets/row/" + std::to_string(i) + "/remove";
      removeButton.tooltip = "Remove";
      for (nuski::ui::Button *button : {&up, &down, &removeButton}) button->flexShrink = 0.f;
      rowSelectors.push_back(&select);

      use.keep(use.toggled.connect(weak, [i](TargetsView &self, bool checked) {
        self.m_impl->selectedRow = static_cast<int>(i);
        if (i < self.m_impl->entries.size()) self.m_impl->entries[i].enabled = checked;
        self.m_impl->markDirty();
      }));
      label.keep(label.changed.connect(weak, [i](TargetsView &self, const std::string &text) {
        self.m_impl->selectedRow = static_cast<int>(i);
        if (i < self.m_impl->entries.size()) self.m_impl->entries[i].label = text;
        self.m_impl->markDirty();
      }));
      url.keep(url.changed.connect(weak, [i](TargetsView &self, const std::string &text) {
        self.m_impl->selectedRow = static_cast<int>(i);
        if (i < self.m_impl->entries.size()) self.m_impl->entries[i].url = text;
        self.m_impl->markDirty();
      }));
      up.keep(up.clicked.connect(weak, [i](TargetsView &self) {
        if (i == 0 || i >= self.m_impl->entries.size()) return;
        std::swap(self.m_impl->entries[i - 1], self.m_impl->entries[i]);
        self.m_impl->selectedRow = static_cast<int>(i - 1);
        self.m_impl->rebuildRows();
        self.m_impl->markDirty();
      }));
      down.keep(down.clicked.connect(weak, [i](TargetsView &self) {
        if (i + 1 >= self.m_impl->entries.size()) return;
        std::swap(self.m_impl->entries[i], self.m_impl->entries[i + 1]);
        self.m_impl->selectedRow = static_cast<int>(i + 1);
        self.m_impl->rebuildRows();
        self.m_impl->markDirty();
      }));
      removeButton.keep(removeButton.clicked.connect(weak, [i](TargetsView &self) {
        if (i >= self.m_impl->entries.size()) return;
        self.m_impl->entries.erase(self.m_impl->entries.begin() + static_cast<std::ptrdiff_t>(i));
        self.m_impl->selectedRow = self.m_impl->entries.empty()
            ? -1
            : std::min(static_cast<int>(i), static_cast<int>(self.m_impl->entries.size()) - 1);
        self.m_impl->rebuildRows();
        self.m_impl->markDirty();
      }));
    }
    if (selectedRow >= static_cast<int>(entries.size())) selectedRow = static_cast<int>(entries.size()) - 1;
    if (entries.empty()) selectedRow = -1;
    updateRowToolbar();
    host->requestRepaint();
  }

  JsonObj targetSetDraft() const {
    JsonArr targets;
    for (const TargetEntry &entry : entries) {
      JsonObj target{{"label", entry.label}, {"url", Platform::trim(entry.url)},
                     {"enabled", entry.enabled}};
      if (!entry.id.empty()) target["id"] = entry.id;
      targets.push_back(std::move(target));
    }
    JsonObj targetSet{{"name", Platform::trim(name ? name->text() : std::string{})},
                      {"description", description ? description->text() : std::string{}},
                      {"targets", std::move(targets)}};
    if (!currentId.empty()) targetSet["id"] = currentId;
    return targetSet;
  }

  void loadTargetSet(std::string targetSetId) {
    if (targetSetId.empty()) return;
    clearEditor(targetSetId);
    const auto seq = loadSeq;
    updateSetSelection();
    const std::string projectId = host->state().projectId;
    host->agent().call("targetSet.get", {{"projectId", projectId}, {"targetSetId", targetSetId}},
        [weak = nuski::WeakRef<TargetsView>(*view), seq, projectId](const JsonObj &result) {
          weak.invoke([&](TargetsView &self) {
            if (self.m_impl->host->state().projectId != projectId || self.m_impl->loadSeq != seq) return;
            self.m_impl->populate(jsonObj(result, "targetSet"));
          });
        },
        [weak = nuski::WeakRef<TargetsView>(*view), seq, projectId](const std::string &message) {
          weak.invoke([&](TargetsView &self) {
            if (self.m_impl->host->state().projectId != projectId || self.m_impl->loadSeq != seq) return;
            self.m_impl->clearEditor();
            self.m_impl->updateSetSelection();
            self.m_impl->host->showToast("Could not load target set", message, nuski::ui::ToastSeverity::Error);
          });
        });
  }

  void populate(const JsonObj &targetSet) {
    ++revision;
    pendingLoad = false;
    loading = true;
    currentId = jsonStr(targetSet, "id");
    name->setText(jsonStr(targetSet, "name"));
    description->setText(jsonStr(targetSet, "description"));
    entries.clear();
    for (const Json &value : jsonArr(targetSet, "targets")) {
      const JsonObj target = jsonValObj(value);
      entries.push_back({jsonStr(target, "id"), jsonBool(target, "enabled", true),
                         jsonStr(target, "label"), jsonStr(target, "url")});
    }
    rebuildRows();
    dirty = false;
    loading = false;
    updateSetSelection();
    updateButtons();
  }

  void updateSetSelection() {
    for (nuski::ui::Button *button : setButtons) {
      if (button) button->states.selected = button->value == currentId;
    }
    host->requestRepaint();
  }

  void importFile() {
    if (host->headlessScreenshotMode()) return;
    const auto files = nuski::window::openFileDialog(nullptr, {"Import target URLs", {}, false,
        {{"Text files", {"txt"}}, {"CSV files", {"csv"}}, {"All files", {"*"}}}, {}});
    if (files.empty()) return;
    std::string error;
    const auto bytes = Platform::readFileBytes(targetsUtf8Path(files.front()), &error);
    if (!bytes) {
      host->showMessage("Could not import targets", error);
      return;
    }
    const bool csv = Platform::toLowerAscii(files.front()).ends_with(".csv");
    const auto targets = importedTargets(*bytes, csv);
    if (!targets) {
      host->showMessage("Could not import targets", "Check CSV quoting and the URL column.");
      return;
    }
    addEntries(*targets);
  }

  void exportFile() {
    if (host->headlessScreenshotMode()) return;
    const auto path = nuski::window::saveFileDialog(nullptr, {"Export target URLs", {}, false,
        {{"CSV files", {"csv"}}, {"Text files", {"txt"}}}, "target-urls.csv"});
    if (!path) return;
    const bool csv = !Platform::toLowerAscii(*path).ends_with(".txt");
    std::string out = csv ? "label,url,enabled\r\n" : "";
    for (const TargetEntry &entry : entries) {
      const auto url = Platform::trim(entry.url);
      if (url.empty()) continue;
      if (csv) {
        out += csvField(entry.label) + "," + csvField(url) + (entry.enabled ? ",true\r\n" : ",false\r\n");
      } else {
        out += url + "\n";
      }
    }
    std::string error;
    if (!Platform::writeFileAtomic(targetsUtf8Path(*path), out, &error)) {
      host->showMessage("Could not export targets", error);
      return;
    }
    host->setStatusMessage("Target URLs exported");
  }
};

TargetsView::TargetsView(AppHost &host)
    : nuski::ui::FlexBox(nuski::ui::Direction::Column, 8.f, 10.f),
      m_impl(std::make_unique<Impl>(host)) {
  m_impl->view = this;
  semanticId = "targetsPage";
  accessibleName = "Targets";

  auto &helper = emplace<HelperBanner>(
      "Organize the exact pages you capture most often. Unchecked rows stay in the set but are skipped by captures and schedules.");
  helper.semanticId = "targets/helper";
  helper.flexShrink = 0.f;

  auto &split = emplace<nuski::ui::Splitter>(nuski::ui::Direction::Row, 0.28f);
  split.semanticId = "targets/split";
  split.minPaneSize = 210.f;
  split.flexGrow = 1.f;

  auto &left = split.emplace<CardBox>("Target sets");
  left.semanticId = "targets/listCard";
  auto &leftActions = left.body.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 6.f);
  leftActions.flexShrink = 0.f;
  auto &newSet = leftActions.emplace<nuski::ui::Button>("New Target Set", nuski::ui::ButtonVariant::Primary);
  newSet.semanticId = "newTargetSet";
  newSet.flexShrink = 0.f;
  auto &scroll = left.body.emplace<nuski::ui::ScrollArea>();
  scroll.semanticId = "targets/setListScroll";
  scroll.flexGrow = 1.f;
  m_impl->setList = &scroll.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Column, 4.f);
  m_impl->setList->semanticId = "targets/setList";

  auto &editor = split.emplace<CardBox>("Target set editor");
  editor.semanticId = "targets/editor";
  auto &nameCaption = editor.body.emplace<nuski::ui::Label>("Name", 12.f, true);
  nameCaption.flexShrink = 0.f;
  m_impl->name = &editor.body.emplace<nuski::ui::LineEdit>();
  m_impl->name->semanticId = "targets/name";
  m_impl->name->placeholder = "Target set name";
  m_impl->name->flexShrink = 0.f;
  auto &descriptionCaption = editor.body.emplace<nuski::ui::Label>("Description", 12.f, true);
  descriptionCaption.flexShrink = 0.f;
  m_impl->description = &editor.body.emplace<nuski::ui::TextEdit>();
  m_impl->description->semanticId = "targets/description";
  m_impl->description->accessibleName = "Description";
  m_impl->description->placeholder = "Description (optional)";
  m_impl->description->preferred.height = 62.f;
  m_impl->description->flexShrink = 0.f;

  auto &toolbar = editor.body.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 6.f);
  toolbar.semanticId = "targets/toolbar";
  toolbar.wrap = true;
  toolbar.flexShrink = 0.f;
  m_impl->add = &toolbar.emplace<nuski::ui::Button>("Add URL");
  m_impl->paste = &toolbar.emplace<nuski::ui::Button>("Paste URLs…");
  m_impl->import = &toolbar.emplace<nuski::ui::Button>("Import…");
  m_impl->exportButton = &toolbar.emplace<nuski::ui::Button>("Export…");
  m_impl->moveUp = &toolbar.emplace<nuski::ui::Button>("Move Up");
  m_impl->moveDown = &toolbar.emplace<nuski::ui::Button>("Move Down");
  m_impl->removeRow = &toolbar.emplace<nuski::ui::Button>("Remove");
  const std::pair<nuski::ui::Button *, const char *> toolbarIds[] = {
      {m_impl->add, "targets/addUrl"}, {m_impl->paste, "targets/pasteUrls"},
      {m_impl->import, "targets/import"}, {m_impl->exportButton, "targets/export"},
      {m_impl->moveUp, "targets/moveUp"}, {m_impl->moveDown, "targets/moveDown"}, {m_impl->removeRow, "targets/removeRow"}};
  for (const auto &[button, id] : toolbarIds) {
    button->semanticId = id;
    button->flexShrink = 0.f;
  }
  m_impl->updateRowToolbar();

  auto &rowsScroll = editor.body.emplace<nuski::ui::ScrollArea>();
  rowsScroll.semanticId = "targets/rowsScroll";
  rowsScroll.flexGrow = 1.f;
  m_impl->rowsBox = &rowsScroll.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Column, 5.f);
  m_impl->rowsBox->semanticId = "targets/rows";

  auto &actions = editor.body.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 8.f);
  actions.semanticId = "targets/actions";
  actions.flexShrink = 0.f;
  m_impl->save = &actions.emplace<nuski::ui::Button>("Save Target Set", nuski::ui::ButtonVariant::Primary);
  m_impl->save->semanticId = "targets/save";
  m_impl->revert = &actions.emplace<nuski::ui::Button>("Revert");
  m_impl->revert->semanticId = "targets/revert";
  m_impl->remove = &actions.emplace<nuski::ui::Button>("Delete Set", nuski::ui::ButtonVariant::Danger);
  m_impl->remove->semanticId = "targets/delete";
  for (nuski::ui::Button *button : {m_impl->save, m_impl->revert, m_impl->remove}) button->flexShrink = 0.f;

  const nuski::WeakRef<TargetsView> weak(*this);
  newSet.keep(newSet.clicked.connect(weak, [weak](TargetsView &self) {
    self.m_impl->host->showTextInput("New Target Set", "Name for the new target set:", "New target set",
        [weak](const std::string &name) {
          weak.invoke([&](TargetsView &view) {
            if (Platform::trim(name).empty()) return;
            JsonObj targetSet{{"name", Platform::trim(name)}, {"description", ""}, {"targets", JsonArr{}}};
            const std::string projectId = view.m_impl->host->state().projectId;
            view.m_impl->host->agent().call("targetSet.save",
                {{"projectId", projectId}, {"targetSet", targetSet}},
                [weak, projectId, revision = view.m_impl->revision](const JsonObj &result) {
                  weak.invoke([&](TargetsView &inner) {
                    if (inner.m_impl->host->state().projectId != projectId) return;
                    inner.m_impl->host->refreshTargetSets();
                    inner.m_impl->host->setStatusMessage("Target set created");
                    if (inner.m_impl->revision != revision) return;
                    inner.selectTargetSetById(jsonStr(jsonObj(result, "targetSet"), "id"));
                  });
                },
                [weak](const std::string &message) {
                  weak.invoke([&](TargetsView &inner) {
                    inner.m_impl->host->showToast("Could not create target set", message, nuski::ui::ToastSeverity::Error);
                  });
                });
          });
        });
  }));
  m_impl->name->keep(m_impl->name->changed.connect(weak, [weak](TargetsView &self, const std::string &) {
    self.m_impl->markDirty();
  }));
  m_impl->description->keep(m_impl->description->changed.connect(weak, [weak](TargetsView &self, const std::string &) {
    self.m_impl->markDirty();
  }));
  m_impl->add->keep(m_impl->add->clicked.connect(weak, [weak](TargetsView &self) {
    self.m_impl->entries.push_back({"", true, "", ""});
    self.m_impl->selectedRow = static_cast<int>(self.m_impl->entries.size()) - 1;
    self.m_impl->rebuildRows();
    self.m_impl->markDirty();
  }));
  m_impl->paste->keep(m_impl->paste->clicked.connect(weak, [weak](TargetsView &self) {
    self.m_impl->host->showTextInput("Paste URLs", "Paste one URL per line. Duplicate lines are added only once.", "",
        [weak](const std::string &text) {
          weak.invoke([&](TargetsView &view) { view.m_impl->addEntries(targetLines(text)); });
        }, true);
  }));
  m_impl->import->keep(m_impl->import->clicked.connect(weak, [weak](TargetsView &self) { self.m_impl->importFile(); }));
  m_impl->exportButton->keep(m_impl->exportButton->clicked.connect(weak, [weak](TargetsView &self) { self.m_impl->exportFile(); }));
  m_impl->moveUp->keep(m_impl->moveUp->clicked.connect(weak, [weak](TargetsView &self) { self.m_impl->moveSelected(-1); }));
  m_impl->moveDown->keep(m_impl->moveDown->clicked.connect(weak, [weak](TargetsView &self) { self.m_impl->moveSelected(1); }));
  m_impl->removeRow->keep(m_impl->removeRow->clicked.connect(weak, [weak](TargetsView &self) { self.m_impl->removeSelected(); }));
  m_impl->save->keep(m_impl->save->clicked.connect(weak, [weak](TargetsView &self) {
    Impl &impl = *self.m_impl;
    if (impl.pendingLoad || impl.editorProject != impl.host->state().projectId) return;
    if (Platform::trim(impl.name->text()).empty()) {
      impl.host->showMessage("Target set needs attention", "Enter a target set name before saving.");
      return;
    }
    const JsonObj draft = impl.targetSetDraft();
    const std::string projectId = impl.host->state().projectId;
    const auto revision = ++impl.revision;
    impl.host->agent().call("targetSet.save", {{"projectId", projectId}, {"targetSet", draft}},
        [weak, projectId, revision](const JsonObj &result) {
          weak.invoke([&](TargetsView &view) {
            if (view.m_impl->host->state().projectId != projectId || view.m_impl->revision != revision) return;
            const JsonObj saved = jsonObj(result, "targetSet");
            view.m_impl->populate(saved.empty() ? view.m_impl->targetSetDraft() : saved);
            view.m_impl->host->refreshTargetSets();
            view.m_impl->host->setStatusMessage("Target set saved");
          });
        },
        [weak, projectId, revision](const std::string &message) {
          weak.invoke([&](TargetsView &view) {
            if (view.m_impl->host->state().projectId != projectId || view.m_impl->revision != revision) return;
            view.m_impl->host->showToast("Could not save target set", message, nuski::ui::ToastSeverity::Error);
          });
        });
  }));
  m_impl->revert->keep(m_impl->revert->clicked.connect(weak, [weak](TargetsView &self) {
    if (!self.m_impl->currentId.empty()) self.m_impl->loadTargetSet(self.m_impl->currentId);
  }));
  m_impl->remove->keep(m_impl->remove->clicked.connect(weak, [weak](TargetsView &self) {
    const std::string id = self.m_impl->currentId;
    if (id.empty()) return;
    self.m_impl->host->showConfirm("Delete target set?", "This target set will be removed permanently. Schedules using it must be changed first.", "Delete Set",
        [weak, id]() {
          weak.invoke([&](TargetsView &view) {
            const std::string projectId = view.m_impl->host->state().projectId;
            view.m_impl->host->agent().call("targetSet.remove",
                {{"projectId", projectId}, {"targetSetId", id}},
                [weak, projectId, id](const JsonObj &) {
                  weak.invoke([projectId, id](TargetsView &inner) {
                    if (inner.m_impl->host->state().projectId != projectId) return;
                    if (inner.m_impl->currentId == id) inner.m_impl->clearEditor();
                    inner.m_impl->host->refreshTargetSets();
                    inner.m_impl->host->setStatusMessage("Target set deleted");
                  });
                },
                [weak](const std::string &message) {
                  weak.invoke([message](TargetsView &inner) {
                    inner.m_impl->host->showToast("Could not delete target set", message, nuski::ui::ToastSeverity::Error);
                  });
                });
          });
        }, true);
  }));
  refreshTargetSets();
}

TargetsView::~TargetsView() = default;

void TargetsView::refreshTargetSets() {
  if (m_impl->editorProject != m_impl->host->state().projectId) m_impl->clearEditor();
  m_impl->sets.clear();
  bool currentStillExists = false;
  for (const Json &value : m_impl->host->state().targetSets) {
    JsonObj targetSet = jsonValObj(value);
    if (targetSet.empty()) continue;
    if (jsonStr(targetSet, "id") == m_impl->currentId) currentStillExists = true;
    m_impl->sets.push_back(std::move(targetSet));
  }
  if (!m_impl->currentId.empty() && !currentStillExists) m_impl->currentId.clear();
  for (const auto &child : m_impl->setList->children()) m_impl->host->uiContext().destroyLater(*child);
  m_impl->setButtons.clear();
  const nuski::WeakRef<TargetsView> weak(*this);
  for (const JsonObj &targetSet : m_impl->sets) {
    const std::string id = jsonStr(targetSet, "id");
    const auto enabled = jsonInt64(targetSet, "enabledCount");
    const std::string text = jsonStr(targetSet, "name") + "\n" + std::to_string(enabled) + " enabled";
    auto &button = m_impl->setList->emplace<nuski::ui::Button>(text, nuski::ui::ButtonVariant::Ghost);
    button.semanticId = "targets/set/" + id;
    button.accessibleName = text;
    button.value = id;
    button.flexShrink = 0.f;
    button.states.selected = id == m_impl->currentId;
    m_impl->setButtons.push_back(&button);
    button.keep(button.clicked.connect(weak, [id](TargetsView &self) { self.selectTargetSetById(id); }));
  }
  if (m_impl->currentId.empty() && !m_impl->sets.empty()) {
    selectTargetSetById(jsonStr(m_impl->sets.front(), "id"));
  } else if (!m_impl->currentId.empty()) {
    m_impl->updateSetSelection();
  } else {
    m_impl->clearEditor();
  }
  m_impl->host->requestRepaint();
}

void TargetsView::selectTargetSetById(const std::string &targetSetId) {
  if (targetSetId.empty() || targetSetId == m_impl->currentId) return;
  m_impl->loadTargetSet(targetSetId);
}

} // namespace CyberSnapper::Gui
