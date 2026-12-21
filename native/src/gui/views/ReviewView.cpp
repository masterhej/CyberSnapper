#include "gui/views/Views.h"

#include "core/PlatformUtil.h"
#include "core/TimeUtil.h"
#include "gui/widgets/ImageCanvas.h"
#include "gui/widgets/OverlayCanvas.h"

#include <nuski/ui/data_views.h>

#include <algorithm>
#include <iomanip>
#include <set>
#include <sstream>

namespace CyberSnapper::Gui {
using namespace nuski::ui;

namespace {
constexpr float kReviewRatio = 0.31f;
constexpr auto kSplitKey = "ui/vNext/reviewSplit";

FlexBox &toolbar(FlexBox &parent) {
  auto &row = parent.emplace<FlexBox>(Direction::Row, 6.f);
  row.align = Align::Center;
  row.flexShrink = 0;
  return row;
}

Button &button(FlexBox &parent, std::string title, std::function<void()> action,
               ButtonVariant variant = ButtonVariant::Tonal) {
  auto &control = parent.emplace<Button>(std::move(title), variant);
  control.keep(control.clicked.connect(std::move(action)));
  return control;
}

std::string targetLabel(const JsonObj &data) {
  const auto name = jsonStr(data, "targetName");
  return name.empty() ? jsonStr(data, "url") : name;
}

std::string changeLabel(const JsonObj &data) {
  if (jsonStr(data, "status") == "missing_baseline" || jsonStr(data, "status") == "error")
    return "—";
  std::ostringstream out;
  out << std::fixed << std::setprecision(2) << jsonDouble(data, "mismatchRatio") * 100 << '%';
  return out.str();
}

struct Comparison {
  std::string id, result, review, note, change, target, summary;
  int revision = 0;

  bool reviewable() const { return !review.empty(); }
};
} // namespace

struct ReviewView::Impl : nuski::WeakAnchor {
  AppHost &m_host;
  SelectBox *m_show;
  LineEdit *m_search;
  Splitter *m_split;
  TableView *m_table;
  Button *m_toggle;
  Button *m_select;
  Button *m_clear;
  HelperBanner *m_summary;
  TabBar *m_tabs;
  StackBox *m_pages;
  ImageCanvas *m_baseline;
  ImageCanvas *m_current;
  ImageCanvas *m_diff;
  OverlayCanvas *m_overlay;
  CheckBox *m_sync;
  TableView *m_baselines;
  Button *m_remove;
  TextEdit *m_reviewNote;
  Button *m_accept;
  Button *m_ignore;
  Button *m_unreview;

  std::vector<Comparison> m_rows;
  std::vector<std::string> m_baselineKeys;
  std::set<std::string> m_batch;
  std::string m_project, m_baselineProject, m_selectedId, m_requestedId;
  int m_revision = -1;
  std::uint64_t m_load = 0;
  std::uint64_t m_saveSeq = 0;
  bool m_saving = false;
  bool m_removing = false;
  bool m_batchNote = false;
  bool m_filling = false;

  Impl(ReviewView &view, AppHost &host) : m_host(host) {
    auto &filters = toolbar(view);
    filters.emplace<Label>("Show");
    m_show = &filters.emplace<SelectBox>(std::vector<SelectBox::Option>{
        {"Unreviewed", "unreviewed", {}}, {"Accepted", "accepted", {}},
        {"Ignored", "ignored", {}}, {"All", "all", {}}});
    m_show->accessibleName = "Show";
    m_show->preferred.width = 154;
    m_search = &filters.emplace<LineEdit>();
    m_search->accessibleName = "Search";
    m_search->placeholder = "Search targets, URLs or browsers";
    m_search->clearable = true;
    m_search->flexGrow = 1;
    m_show->keep(m_show->changed.connect([this](std::size_t) { filterChanged(); }));
    m_search->keep(m_search->changed.connect([this](const std::string &) { filterChanged(); }));
    button(filters, "Refresh", [this] {
      if (!m_selectedId.empty() && m_project == m_host.state().projectId) {
        ++m_load;
        clearImages("Loading image…");
        resolve(m_selectedId);
      }
      m_host.refreshComparisons();
      m_host.refreshBaselines();
    });

    m_split = &view.emplace<Splitter>(Direction::Row, kReviewRatio);
    m_split->semanticId = "compareSplit";
    m_split->flexGrow = 1;
    m_split->minFirst = 260.f;
    m_split->minSecond = 460.f;
    auto &left = m_split->emplace<FlexBox>(Direction::Column, 6.f);
    m_table = &left.emplace<TableView>();
    m_table->accessibleName = "Comparisons";
    m_table->flexGrow = 1;
    m_table->setColumns({{"review", "Review", 98, 75, false}, {"result", "Result", 122, 70, false},
                         {"change", "Change", 76, 65, false}, {"target", "Target", 170, 80, false}});
    m_table->setRowKeyProvider([this](std::size_t i) { return m_rows.at(i).id; });
    m_table->keep(m_table->selectionChanged.connect([this](std::size_t) {
      m_requestedId.clear();
      showSelection();
    }));
    auto &batch = toolbar(left);
    batch.wrap = true;
    m_toggle = &button(batch, "Toggle Batch", [this] {
      const auto *row = selected();
      if (!row || !row->reviewable()) return;
      if (!m_batch.erase(row->id)) m_batch.insert(row->id);
      batchChanged();
    });
    m_select = &button(batch, "Select Visible", [this] {
      for (const auto &row : m_rows)
        if (row.reviewable()) m_batch.insert(row.id);
      batchChanged();
    });
    m_clear = &button(batch, "Clear Batch", [this] {
      m_batch.clear();
      batchChanged();
    }, ButtonVariant::Ghost);

    auto &detail = m_split->emplace<FlexBox>(Direction::Column, 6.f);
    m_summary = &detail.emplace<HelperBanner>();
    m_summary->flexShrink = 0;
    m_summary->allowElide = true;
    m_tabs = &detail.emplace<TabBar>();
    m_tabs->flexShrink = 0;
    m_tabs->addTab("side", "Side by side");
    m_tabs->addTab("overlay", "Overlay");
    m_tabs->addTab("diff", "Difference");
    m_tabs->addTab("baselines", "Baselines");
    m_pages = &detail.emplace<StackBox>();
    m_pages->flexGrow = 1;
    buildViewers();
    buildBaselines();
    m_tabs->keep(m_tabs->changed.connect([this](const std::string &) {
      m_pages->active = m_tabs->currentIndex();
      if (m_tabs->currentKey() == "baselines") m_host.refreshBaselines();
      m_host.requestRepaint();
    }));

    m_reviewNote = &detail.emplace<TextEdit>();
    m_reviewNote->accessibleName = "Review note";
    m_reviewNote->wordWrap = true;
    m_reviewNote->preferred.height = 62;
    m_reviewNote->flexShrink = 0;
    auto &actions = toolbar(detail);
    actions.wrap = true;
    m_accept = &button(actions, "Accept & Update Baseline", [this] { review("accepted"); },
                       ButtonVariant::Primary);
    m_accept->semanticId = "reviewAccept";
    m_accept->tooltip = "Accept and update baseline (A)";
    m_ignore = &button(actions, "Ignore This Result", [this] { review("ignored"); });
    m_ignore->tooltip = "Ignore (I)";
    m_unreview = &button(actions, "Mark Unreviewed", [this] { review("unreviewed"); });
    m_unreview->tooltip = "Mark unreviewed (U)";
  }

  void buildViewers() {
    auto &side = m_pages->emplace<FlexBox>(Direction::Column, 4.f);
    auto &controls = toolbar(side);
    auto zoomButton = [this, &controls](const char *label, void (ImageCanvas::*action)()) {
      button(controls, label, [this, action] {
        if (m_current->hasImage()) (m_current->*action)();
        if (!m_sync->states.checked || !m_current->hasImage()) (m_baseline->*action)();
      });
    };
    zoomButton("Fit", &ImageCanvas::fit);
    zoomButton("100%", &ImageCanvas::zoomActual);
    zoomButton("-", &ImageCanvas::zoomOut);
    zoomButton("+", &ImageCanvas::zoomIn);
    m_sync = &controls.emplace<CheckBox>("Sync pan & zoom", true);
    auto &pair = side.emplace<FlexBox>(Direction::Row, 8.f);
    pair.flexGrow = 1;
    auto pane = [&pair](const char *label) {
      auto &column = pair.emplace<FlexBox>(Direction::Column, 4.f);
      column.flexGrow = 1;
      column.emplace<Label>(label, 13.f, true).flexShrink = 0;
      auto &canvas = column.emplace<ImageCanvas>();
      canvas.accessibleName = label;
      canvas.flexGrow = 1;
      return &canvas;
    };
    m_baseline = pane("Baseline");
    m_current = pane("Current");
    m_current->keep(m_current->viewChanged.connect([this] {
      if (m_sync->states.checked) m_baseline->copyViewFrom(*m_current);
      m_host.requestRepaint();
    }));
    m_baseline->keep(m_baseline->viewChanged.connect([this] {
      if (m_sync->states.checked) m_current->copyViewFrom(*m_baseline);
      m_host.requestRepaint();
    }));
    m_sync->keep(m_sync->toggled.connect([this](bool checked) {
      if (checked) m_baseline->copyViewFrom(*m_current);
      m_host.requestRepaint();
    }));

    auto &overlay = m_pages->emplace<FlexBox>(Direction::Column, 4.f);
    auto &settings = toolbar(overlay);
    auto &mode = settings.emplace<SelectBox>(std::vector<SelectBox::Option>{
        {"Opacity", "opacity", {}}, {"Wipe", "wipe", {}}});
    mode.accessibleName = "Overlay mode";
    auto &slider = settings.emplace<Slider>(0.f, 100.f, 50.f, 1.f);
    slider.accessibleName = "Opacity or wipe position";
    slider.flexGrow = 1;
    m_overlay = &overlay.emplace<OverlayCanvas>();
    m_overlay->flexGrow = 1;
    mode.keep(mode.changed.connect([this](std::size_t index) {
      m_overlay->setWipeMode(index == 1);
      m_host.requestRepaint();
    }));
    slider.keep(slider.valueChanged.connect([this](float value) {
      m_overlay->setOpacity(value / 100.f);
      m_host.requestRepaint();
    }));
    m_diff = &m_pages->emplace<ImageCanvas>("No difference image");
    m_diff->accessibleName = "Difference";
    m_diff->keep(m_diff->viewChanged.connect([this] { m_host.requestRepaint(); }));
  }

  void buildBaselines() {
    auto &page = m_pages->emplace<FlexBox>(Direction::Column, 6.f);
    m_baselines = &page.emplace<TableView>();
    m_baselines->accessibleName = "Baselines";
    m_baselines->flexGrow = 1;
    m_baselines->setColumns({{"target", "Target", 210, 90, false}, {"engine", "Browser", 110, 70, false},
                             {"viewport", "Viewport", 120, 80, false}, {"updated", "Updated", 180, 90, false},
                             {"key", "Comparison key", 300, 120, false}});
    m_baselines->setRowKeyProvider([this](std::size_t i) { return m_baselineKeys.at(i); });
    m_remove = &button(toolbar(page), "Remove Selected Baseline", [this] { removeBaseline(); },
                       ButtonVariant::Danger);
    m_baselines->keep(m_baselines->selectionChanged.connect([this](std::size_t) {
      updateRemoveButton();
    }));
  }

  void updateRemoveButton() {
    m_remove->states.enabled = !m_removing && m_baselineProject == m_host.state().projectId &&
                               m_baselines->selectedRow() < m_baselineKeys.size();
  }

  void fillBaselines() {
    const auto index = m_baselines->selectedRow();
    const auto &state = m_host.state();
    const auto key = m_baselineProject == state.projectId && index < m_baselineKeys.size()
                         ? m_baselineKeys[index] : std::string{};
    m_baselineProject = state.projectId;
    m_baselineKeys.clear();
    std::vector<std::vector<std::string>> rows;
    for (const auto &value : state.baselines) {
      const auto data = jsonValObj(value);
      const auto artifact = jsonObj(data, "artifact");
      m_baselineKeys.push_back(jsonStr(data, "comparisonKey"));
      rows.push_back({targetLabel(artifact), humanizeToken(jsonStr(artifact, "engine")),
                      jsonStr(artifact, "viewportName"), formatLocalDisplay(jsonStr(data, "updatedAt")),
                      m_baselineKeys.back()});
    }
    m_baselines->clearSelection();
    m_baselines->setRows(std::move(rows));
    const auto it = std::find(m_baselineKeys.begin(), m_baselineKeys.end(), key);
    if (it != m_baselineKeys.end()) m_baselines->selectRow(it - m_baselineKeys.begin());
    updateRemoveButton();
    m_host.requestRepaint();
  }

  void removeBaseline() {
    const auto index = m_baselines->selectedRow();
    if (m_removing || index >= m_baselineKeys.size() || m_baselineProject != m_host.state().projectId) return;
    const auto key = m_baselineKeys[index];
    const auto project = m_baselineProject;
    const nuski::WeakRef<Impl> weak(*this);
    m_host.showConfirm("Remove baseline?", "Future captures will have no baseline for " + key +
                       ". Historical comparisons will remain available.", "Remove",
                       [weak, project, key] {
      weak.invoke([&](Impl &self) {
        if (self.m_removing || project != self.m_host.state().projectId) return;
        self.m_removing = true;
        self.updateRemoveButton();
        self.m_host.requestRepaint();
        self.m_host.agent().call("baseline.remove", {{"projectId", project}, {"comparisonKey", key}},
          [weak, project, key](const JsonObj &) {
            weak.invoke([&](Impl &s) {
              s.m_removing = false;
              const auto index = s.m_baselines->selectedRow();
              if (project == s.m_baselineProject && index < s.m_baselineKeys.size() &&
                  s.m_baselineKeys[index] == key)
                s.m_baselines->clearSelection();
              s.updateRemoveButton();
              s.m_host.requestRepaint();
              if (project == s.m_host.state().projectId) s.m_host.refreshBaselines();
            });
          },
          [weak, project](const std::string &error) {
            weak.invoke([&](Impl &s) {
              s.m_removing = false;
              s.updateRemoveButton();
              s.m_host.requestRepaint();
              if (project == s.m_host.state().projectId)
                s.m_host.showToast("Could not remove baseline", error, ToastSeverity::Error);
            });
          });
      });
    }, true);
  }

  const Comparison *selected() const {
    const auto index = m_table->selectedRow();
    return index < m_rows.size() ? &m_rows[index] : nullptr;
  }

  void filterChanged() {
    if (m_filling) return;
    m_requestedId.clear();
    m_batch.clear();
    fillComparisons();
  }

  void fillComparisons(const std::string &requestedId = {}) {
    const auto &state = m_host.state();
    if (m_project != state.projectId) {
      m_project = state.projectId;
      m_selectedId.clear();
      m_requestedId.clear();
      m_batch.clear();
      ++m_saveSeq;
      m_saving = false;
      ++m_load;
      clearImages("Select a review result");
    }
    if (!requestedId.empty()) m_requestedId = requestedId;

    const auto filter = m_show->currentData();
    const auto search = Platform::trim(m_search->text());
    const auto wanted = m_requestedId.empty() ? m_selectedId : m_requestedId;
    std::size_t index = TableView::kNone;
    std::set<std::string> remaining;
    m_rows.clear();
    for (const auto &value : state.comparisons) {
      const auto data = jsonValObj(value);
      const auto review = jsonObj(data, "review");
      Comparison row;
      row.id = jsonStr(data, "id");
      row.result = jsonStr(data, "status");
      if (row.result != "matched" && !jsonIsNull(data, "review"))
        row.review = jsonStr(review, "status", "unreviewed");
      if (row.id.empty() || (!filter.empty() && filter != "all" && filter != row.review)) continue;
      row.target = targetLabel(data);
      const auto engine = jsonStr(data, "engine");
      const auto viewport = jsonStr(data, "viewportName");
      if (!search.empty() && !Platform::containsInsensitive(
          row.target + " " + jsonStr(data, "url") + " " + jsonStr(data, "targetSetName") +
          " " + engine + " " + viewport, search)) continue;
      row.revision = jsonInt(review, "revision");
      row.note = jsonStr(review, "note");
      row.change = changeLabel(data);
      row.summary = row.target + "  ·  " + humanizeToken(row.result) + "  " + row.change;
      if (!engine.empty()) row.summary += "  ·  " + humanizeToken(engine);
      if (!viewport.empty()) row.summary += "  ·  " + viewport;
      if (row.reviewable() && m_batch.contains(row.id)) remaining.insert(row.id);
      if (row.id == wanted) index = m_rows.size();
      m_rows.push_back(std::move(row));
    }

    m_batch = std::move(remaining);
    if (index != TableView::kNone) m_requestedId.clear();
    else if (!m_rows.empty() && m_requestedId.empty()) index = 0;
    m_table->clearSelection();
    displayRows();
    if (index != TableView::kNone) m_table->selectRow(index);
    else showSelection();
  }

  void displayRows() {
    std::vector<std::vector<std::string>> rows;
    for (const auto &row : m_rows) {
      auto label = row.reviewable() ? humanizeToken(row.review) : "—";
      if (m_batch.contains(row.id)) label = "✓ " + label;
      rows.push_back({label, humanizeToken(row.result), row.change, row.target});
    }
    m_table->setRows(std::move(rows));
  }

  void batchChanged() {
    displayRows();
    showSelection();
  }

  void updateActions() {
    const auto *row = selected();
    const bool batch = !m_batch.empty();
    const bool canReview = !m_saving && (batch || (row && row->reviewable()));
    const bool hasError = batch ? std::any_of(m_rows.begin(), m_rows.end(), [this](const Comparison &item) {
      return m_batch.contains(item.id) && item.result == "error";
    }) : row && row->result == "error";
    m_toggle->states.enabled = !m_saving && row && row->reviewable();
    m_select->states.enabled = !m_saving && std::any_of(m_rows.begin(), m_rows.end(),
        [](const Comparison &item) { return item.reviewable(); });
    m_clear->states.enabled = !m_saving && batch;
    m_accept->states.enabled = canReview && !hasError;
    m_ignore->states.enabled = m_unreview->states.enabled = canReview;
    m_reviewNote->states.enabled = canReview;
  }

  void clearImages(const std::string &message) {
    m_baseline->clear(message);
    m_current->clear(message);
    m_diff->clear(message);
    m_overlay->clear();
  }

  void showSelection() {
    const auto *row = selected();
    updateActions();
    const auto id = row ? row->id : std::string{};
    const bool changed = id != m_selectedId;
    m_selectedId = id;
    auto summary = row ? row->summary : "No results selected. Try another filter or search.";
    if (!m_batch.empty()) summary = std::to_string(m_batch.size()) + " in batch  ·  " + summary;
    m_summary->setText(summary);
    m_summary->tooltip = summary;
    const bool batch = !m_batch.empty();
    if (!batch) {
      m_reviewNote->placeholder = "Review note (optional)";
      if (m_batchNote || changed || !row || m_revision != row->revision)
        m_reviewNote->setText(row ? row->note : "");
    } else {
      m_reviewNote->placeholder = "Batch note (leave blank to keep existing notes)";
      if (!m_batchNote) m_reviewNote->setText("");
    }
    m_batchNote = batch;
    m_revision = row ? row->revision : -1;
    if (changed) {
      ++m_load;
      clearImages(row ? "Loading image…" : "Select a review result");
      if (row) resolve(id);
    }
    m_host.requestRepaint();
  }

  void resolve(const std::string &id) {
    const auto project = m_project;
    const auto load = m_load;
    const nuski::WeakRef<Impl> weak(*this);
    m_host.agent().call("comparison.resolve", {{"projectId", project}, {"comparisonId", id}},
      [weak, project, load](const JsonObj &result) {
        weak.invoke([&](Impl &self) {
          if (load != self.m_load || project != self.m_host.state().projectId) return;
          auto loadImage = [&](ImageCanvas &canvas, const char *field, const char *missing) {
            const auto path = jsonStr(result, field);
            if (path.empty()) canvas.clear(missing);
            else canvas.loadFile(std::u8string(path.begin(), path.end()));
          };
          loadImage(*self.m_baseline, "baselinePath", "No saved baseline");
          loadImage(*self.m_current, "currentPath", "Current image unavailable");
          loadImage(*self.m_diff, "diffPath", "No difference image");
          self.m_overlay->setImages(self.m_baseline->cacheKey(), self.m_baseline->image(),
                                    self.m_current->cacheKey(), self.m_current->image());
          self.m_host.requestRepaint();
        });
      },
      [weak, project, load](const std::string &error) {
        weak.invoke([&](Impl &self) {
          if (load != self.m_load || project != self.m_host.state().projectId) return;
          self.clearImages(error);
          self.m_host.requestRepaint();
        });
      });
  }

  void review(const std::string &status) {
    if (!m_ignore->states.enabled || (status == "accepted" && !m_accept->states.enabled) ||
        m_project != m_host.state().projectId) return;
    JsonArr items;
    for (const auto &row : m_rows) {
      if (m_batch.empty() ? row.id != m_selectedId : !m_batch.contains(row.id)) continue;
      const auto &note = !m_batch.empty() && m_reviewNote->text().empty() ? row.note : m_reviewNote->text();
      items.emplace_back(JsonObj{{"comparisonId", row.id}, {"status", status},
                                 {"expectedRevision", row.revision}, {"note", note}});
    }
    if (items.empty()) return;
    if (items.size() > 500) {
      m_host.showMessage("Batch too large", "Select up to 500 comparisons at a time.");
      return;
    }
    if (items.size() > 1 && status == "accepted") {
      const auto count = std::to_string(items.size());
      m_host.showConfirm("Update baselines?", "Accept " + count +
                         " comparisons and use their current images as baselines?", "Accept & Update",
        [weak = nuski::WeakRef<Impl>(*this), project = m_project, items = std::move(items)] {
          weak.invoke([&](Impl &self) {
            if (project == self.m_host.state().projectId) self.submit(items);
          });
        });
    } else {
      submit(items);
    }
  }

  void submit(const JsonArr &items) {
    if (m_saving) return;
    const auto saveSeq = ++m_saveSeq;
    m_saving = true;
    updateActions();
    m_host.requestRepaint();
    const bool batch = items.size() > 1;
    JsonObj params = batch ? JsonObj{{"items", items}} : jsonValObj(items.front());
    params["projectId"] = m_project;
    const auto project = m_project;
    const nuski::WeakRef<Impl> weak(*this);
    m_host.agent().call(batch ? "comparison.review.batch" : "comparison.review.set", params,
      [weak, project, saveSeq](const JsonObj &result) {
        weak.invoke([&](Impl &self) {
          if (saveSeq != self.m_saveSeq || project != self.m_host.state().projectId) return;
          self.m_saving = false;
          const auto failures = jsonArr(result, "failures");
          if (failures.empty()) {
            self.m_batch.clear();
            self.m_host.setStatusMessage("Review saved");
          } else {
            for (const auto &item : jsonArr(result, "comparisons"))
              self.m_batch.erase(jsonStr(jsonValObj(item), "id"));
            self.m_host.showToast(std::to_string(failures.size()) +
                                  (failures.size() == 1 ? " review failed" : " reviews failed"),
                                  jsonStr(jsonValObj(failures.front()), "message"), ToastSeverity::Error);
          }
          self.displayRows();
          self.showSelection();
          self.m_host.refreshComparisons();
          self.m_host.refreshBaselines();
          self.m_host.refreshDashboard();
        });
      },
      [weak, project, saveSeq](const std::string &error) {
        weak.invoke([&](Impl &self) {
          if (saveSeq != self.m_saveSeq || project != self.m_host.state().projectId) return;
          self.m_saving = false;
          self.updateActions();
          self.m_host.requestRepaint();
          self.m_host.showToast("Could not save review", error, ToastSeverity::Error);
        });
      });
  }
};

ReviewView::ReviewView(AppHost &host)
    : FlexBox(Direction::Column, 8.f, 10.f), m_impl(std::make_unique<Impl>(*this, host)) {
  refreshComparisons();
  refreshBaselines();
}
ReviewView::~ReviewView() = default;

void ReviewView::refreshComparisons() { m_impl->fillComparisons(); }
void ReviewView::refreshBaselines() { m_impl->fillBaselines(); }

void ReviewView::selectComparisonById(const std::string &comparisonId) {
  if (comparisonId.empty()) return;
  auto &impl = *m_impl;
  impl.m_filling = true;
  impl.m_show->selectData("all", false);
  impl.m_search->setText("");
  impl.m_filling = false;
  impl.m_batch.clear();
  impl.m_tabs->select(0);
  impl.fillComparisons(comparisonId);
}

bool ReviewView::prepareScreenshotScene() {
  auto &impl = *m_impl;
  impl.m_tabs->select(0);
  for (std::size_t i = 0; i < impl.m_rows.size(); ++i) {
    if (!Platform::containsInsensitive(impl.m_rows[i].result, "changed")) continue;
    impl.m_table->selectRow(i);
    return impl.m_current->hasImage();
  }
  return false;
}

bool ReviewView::handleShortcutKey(const nuski::window::KeyEvent &e, UiContext &ctx) {
  auto &impl = *m_impl;
  if (!e.pressed || e.repeat || e.mods != nuski::window::ModNone ||
      ctx.focused() == impl.m_reviewNote || ctx.focused() == impl.m_search ||
      impl.m_host.overlayStack().top() || impl.m_tabs->currentKey() == "baselines") return false;
  switch (e.key) {
  case Key::A: impl.review("accepted"); break;
  case Key::I: impl.review("ignored"); break;
  case Key::U: impl.review("unreviewed"); break;
  default: return false;
  }
  return true;
}

void ReviewView::saveLayoutState(AppSettings &settings) const {
  settings.setDouble(kSplitKey, m_impl->m_split->ratio());
}

void ReviewView::restoreLayoutState(const AppSettings &settings) {
  m_impl->m_split->setRatio(static_cast<float>(settings.getDouble(kSplitKey, kReviewRatio)));
}

void ReviewView::resetLayoutState() { m_impl->m_split->setRatio(kReviewRatio); }

} // namespace CyberSnapper::Gui
