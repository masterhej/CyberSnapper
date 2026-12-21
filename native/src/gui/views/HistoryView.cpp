#include "gui/views/Views.h"

#include "core/PlatformUtil.h"
#include "core/TimeUtil.h"

#include <nuski/ui/data_views.h>
#include <nuski/ui/desktop_controls.h>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>
#include <vector>

namespace CyberSnapper::Gui {

namespace {

std::filesystem::path historyUtf8Path(std::string_view text) {
  return std::filesystem::path(std::u8string(text.begin(), text.end()));
}

std::string historyDisplayTime(const std::string &iso) {
  return iso.empty() ? std::string("—") : formatLocalDisplay(iso);
}

bool historyActiveStatus(const std::string &status) {
  return status == "queued" || status == "preparing" || status == "running" || status == "cancelling";
}

std::string artifactFormatLabel(const JsonObj &artifact) {
  const std::string format = Platform::toLowerAscii(jsonStr(artifact, "format"));
  std::string label = Platform::toUpperAscii(format);
  if (format == "webp") label = "WebP";
  if (jsonStr(artifact, "variant", "original") == "portfolio") label += " · Portfolio";
  return label;
}

std::string artifactProvenance(const JsonObj &artifact) {
  const JsonObj blocking = jsonObj(artifact, "contentBlocking");
  if (blocking.empty()) return {};
  std::vector<std::string> lines;
  const std::string digest = jsonStr(blocking, "rulesetDigest");
  if (!digest.empty()) lines.push_back("Rules snapshot " + digest.substr(0, 12));
  else lines.push_back("No rules snapshot (built-in consent handling only)");
  lines.push_back(std::to_string(jsonInt64(blocking, "blockedSubresources")) + " subresource(s) blocked · " +
                  std::to_string(jsonInt64(blocking, "cosmeticRulesApplied")) + " cosmetic rule(s)");
  lines.push_back("Consent actions: " + std::to_string(jsonInt64(blocking, "consentActionsAttempted")) +
                  " attempted, " + std::to_string(jsonInt64(blocking, "consentActionsSucceeded")) + " succeeded");
  if (jsonBool(blocking, "staleCache")) lines.push_back("Stale or missing list cache");
  for (const Json &warning : jsonArr(blocking, "warnings")) {
    const std::string text = jsonValStr(warning);
    if (!text.empty()) lines.push_back("Warning: " + text);
  }
  return Platform::join(lines, "\n");
}

} // namespace

struct HistoryView::Impl {
  explicit Impl(AppHost &host) : host(&host) {}

  AppHost *host;
  HistoryView *view = nullptr;
  nuski::ui::LineEdit *search = nullptr;
  SelectBox *statusFilter = nullptr;
  SelectBox *sourceFilter = nullptr;
  nuski::ui::Splitter *split = nullptr;
  nuski::ui::TableView *jobsTable = nullptr;
  nuski::ui::TableView *artifactsTable = nullptr;
  HelperBanner *jobSummary = nullptr;
  nuski::ui::Button *openArtifact = nullptr;
  nuski::ui::Button *openFolder = nullptr;
  nuski::ui::Button *baseline = nullptr;
  nuski::ui::Button *retry = nullptr;
  nuski::ui::Button *cancel = nullptr;
  nuski::ui::Button *refresh = nullptr;
  std::vector<JsonObj> filteredJobs;
  std::vector<JsonObj> artifacts;
  std::string selectedJobId;
  std::string loadedJobId;
  std::size_t loadSeq = 0;
  std::string selectedArtifactId;
  bool filling = false;

  JsonObj selectedJob() const {
    const std::size_t row = jobsTable ? jobsTable->selectedRow() : nuski::ui::TableView::kNone;
    return row < filteredJobs.size() ? filteredJobs[row] : JsonObj{};
  }

  JsonObj selectedArtifact() const {
    const std::size_t row = artifactsTable ? artifactsTable->selectedRow() : nuski::ui::TableView::kNone;
    return row < artifacts.size() ? artifacts[row] : JsonObj{};
  }

  bool artifactEligible(const JsonObj &artifact) const {
    return !artifact.empty() && jsonStr(artifact, "status") == "succeeded" &&
           jsonStr(artifact, "variant", "original") == "original" &&
           Platform::toLowerAscii(jsonStr(artifact, "format")) != "pdf";
  }

  void updateButtons() {
    const JsonObj artifact = selectedArtifact();
    const bool hasArtifact = !artifact.empty();
    const bool hasJob = !selectedJobId.empty();
    if (openArtifact) openArtifact->states.enabled = hasArtifact;
    if (openFolder) openFolder->states.enabled = hasArtifact;
    if (baseline) baseline->states.enabled = artifactEligible(artifact);
    if (retry) retry->states.enabled = hasJob;
    if (cancel) cancel->states.enabled = hasJob && historyActiveStatus(jsonStr(selectedJob(), "status"));
    if (artifactsTable) artifactsTable->tooltip = hasArtifact ? artifactProvenance(artifact) : std::string{};
  }

  void setArtifacts(const JsonArr &values) {
    const std::string previous = selectedArtifactId;
    artifacts.clear();
    std::vector<std::vector<std::string>> rows;
    for (const Json &value : values) {
      JsonObj artifact = jsonValObj(value);
      if (artifact.empty()) continue;
      rows.push_back({jsonStr(artifact, "viewportName"),
                      jsonStr(artifact, "engine") + " · " + jsonStr(artifact, "colorScheme", "light"),
                      artifactFormatLabel(artifact),
                      std::to_string(jsonInt(artifact, "width")) + "×" + std::to_string(jsonInt(artifact, "height")),
                      jsonStr(artifact, "status"), jsonStr(artifact, "url"), jsonStr(artifact, "relativePath")});
      artifacts.push_back(std::move(artifact));
    }
    artifactsTable->setRows(std::move(rows));
    std::size_t select = nuski::ui::TableView::kNone;
    for (std::size_t i = 0; i < artifacts.size(); ++i) {
      if (jsonStr(artifacts[i], "id") == previous) select = i;
    }
    if (select == nuski::ui::TableView::kNone && !artifacts.empty()) select = 0;
    selectedArtifactId.clear();
    if (select != nuski::ui::TableView::kNone) {
      artifactsTable->selectRow(select);
      selectedArtifactId = jsonStr(artifacts[select], "id");
    } else {
      artifactsTable->clearSelection();
    }
    updateButtons();
    host->requestRepaint();
  }

  void loadJob(const std::string &jobId) {
    if (jobId.empty()) return;
    const auto seq = ++loadSeq;
    const auto projectId = host->state().projectId;
    if (selectedJobId != jobId) selectedArtifactId.clear();
    selectedJobId = jobId;
    loadedJobId.clear();
    jobSummary->setText("Loading capture job…");
    artifacts.clear();
    artifactsTable->setRows({});
    artifactsTable->clearSelection();
    updateButtons();
    host->requestRepaint();
    const nuski::WeakRef<HistoryView> weak(*view);
    host->agent().call("job.get", {{"projectId", projectId}, {"jobId", jobId}},
        [weak, jobId, projectId, seq](const JsonObj &result) {
          weak.invoke([&](HistoryView &self) {
            Impl &impl = *self.m_impl;
            if (impl.loadSeq != seq || impl.host->state().projectId != projectId) return;
            const JsonObj job = jsonObj(result, "job");
            const std::string error = jsonStr(job, "error");
            const auto files = jsonInt64(job, "completedArtifacts") + jsonInt64(job, "failedArtifacts");
            impl.jobSummary->setText(jsonStr(job, "status") + " · started " +
                                     historyDisplayTime(jsonStr(job, "startedAt")) + " · finished " +
                                     historyDisplayTime(jsonStr(job, "finishedAt")) + " · " +
                                     std::to_string(files) + " file" + (files == 1 ? "" : "s") +
                                     (error.empty() ? std::string{} : " · " + error));
            impl.loadedJobId = jobId;
            impl.setArtifacts(jsonArr(job, "artifacts"));
          });
        },
        [weak, projectId, seq](const std::string &message) {
          weak.invoke([&](HistoryView &self) {
            Impl &impl = *self.m_impl;
            if (impl.loadSeq != seq || impl.host->state().projectId != projectId) return;
            impl.jobSummary->setText("Could not load capture job");
            impl.host->showToast("Could not load capture job", message, nuski::ui::ToastSeverity::Error);
            impl.host->requestRepaint();
          });
        });
  }

  void selectJob(std::size_t row) {
    if (row >= filteredJobs.size()) return;
    const std::string id = jsonStr(filteredJobs[row], "id");
    if (id.empty()) return;
    if (jobsTable->selectedRow() != row) {
      filling = true;
      jobsTable->selectRow(row);
      filling = false;
    }
    loadJob(id);
  }

  void resolveArtifact(bool folder) {
    const JsonObj artifact = selectedArtifact();
    const std::string artifactId = jsonStr(artifact, "id");
    if (artifactId.empty()) return;
    const nuski::WeakRef<HistoryView> weak(*view);
    host->agent().call("artifact.resolve", {{"artifactId", artifactId}},
        [weak, folder](const JsonObj &result) {
          weak.invoke([&](HistoryView &self) {
            const std::string absolute = jsonStr(result, "absolutePath");
            const std::filesystem::path path = historyUtf8Path(absolute);
            std::error_code ec;
            if (absolute.empty() || !std::filesystem::exists(path, ec)) {
              self.m_impl->host->showMessage("Missing artifact", "The artifact file no longer exists.");
              return;
            }
            std::string error;
            const std::filesystem::path target = folder ? path.parent_path() : path;
            if (!Platform::openDesktopPath(target, &error)) {
              self.m_impl->host->showToast("Could not open artifact", error, nuski::ui::ToastSeverity::Error);
            }
          });
        },
        [weak](const std::string &message) {
          weak.invoke([&](HistoryView &self) { self.m_impl->host->showToast("Could not resolve artifact", message, nuski::ui::ToastSeverity::Error); });
        });
  }
};

HistoryView::HistoryView(AppHost &host)
    : nuski::ui::FlexBox(nuski::ui::Direction::Column, 8.f, 10.f),
      m_impl(std::make_unique<Impl>(host)) {
  m_impl->view = this;
  semanticId = "historyPage";
  accessibleName = "History";

  auto &filters = emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 8.f);
  filters.semanticId = "history/filters";
  filters.align = nuski::ui::Align::Center;
  filters.flexShrink = 0.f;
  auto &filterLabel = filters.emplace<nuski::ui::Label>("Filter", 13.f, true);
  filterLabel.flexShrink = 0.f;
  m_impl->search = &filters.emplace<nuski::ui::LineEdit>();
  m_impl->search->semanticId = "history/search";
  m_impl->search->accessibleName = "Filter search";
  m_impl->search->placeholder = "Search job ID, URL, or error…";
  m_impl->search->flexGrow = 1.f;
  m_impl->statusFilter = &filters.emplace<SelectBox>(std::vector<SelectBox::Option>{
      {"All statuses", "all"}, {"queued", "queued"}, {"preparing", "preparing"}, {"running", "running"},
      {"succeeded", "succeeded"}, {"partial", "partial"}, {"failed", "failed"}, {"cancelled", "cancelled"},
      {"interrupted", "interrupted"}});
  m_impl->statusFilter->semanticId = "history/statusFilter";
  m_impl->statusFilter->accessibleName = "Status";
  m_impl->statusFilter->flexShrink = 0.f;
  m_impl->sourceFilter = &filters.emplace<SelectBox>(std::vector<SelectBox::Option>{
      {"All sources", "all"}, {"gui", "gui"}, {"cli", "cli"}, {"api", "api"}, {"retry", "retry"}, {"schedule", "schedule"}});
  m_impl->sourceFilter->semanticId = "history/sourceFilter";
  m_impl->sourceFilter->accessibleName = "Source";
  m_impl->sourceFilter->flexShrink = 0.f;

  m_impl->split = &emplace<nuski::ui::Splitter>(nuski::ui::Direction::Column, 0.62f);
  m_impl->split->semanticId = "historySplit";
  m_impl->split->accessibleName = "History jobs and files";
  m_impl->split->minPaneSize = 150.f;
  m_impl->split->flexGrow = 1.f;

  auto &jobsGroup = m_impl->split->emplace<CardBox>("Capture jobs");
  jobsGroup.semanticId = "history/jobsGroup";
  m_impl->jobsTable = &jobsGroup.body.emplace<nuski::ui::TableView>();
  m_impl->jobsTable->semanticId = "history/jobs";
  m_impl->jobsTable->accessibleName = "Capture jobs";
  m_impl->jobsTable->flexGrow = 1.f;
  m_impl->jobsTable->setColumns({{"created", "Created", 160.f, 100.f, true, true},
                                 {"status", "Status", 105.f, 72.f, true, true},
                                 {"source", "Source", 210.f, 74.f, true, true},
                                 {"createdFiles", "Files created", 96.f, 76.f, true, true},
                                 {"fileErrors", "File errors", 88.f, 72.f, true, true}});
  m_impl->jobSummary = &jobsGroup.body.emplace<HelperBanner>("Select a capture job to see its files and details.");
  m_impl->jobSummary->semanticId = "history/jobSummary";
  m_impl->jobSummary->flexShrink = 0.f;

  auto &artifactsGroup = m_impl->split->emplace<CardBox>("Files from the selected job");
  artifactsGroup.semanticId = "history/artifactsGroup";
  m_impl->artifactsTable = &artifactsGroup.body.emplace<nuski::ui::TableView>();
  m_impl->artifactsTable->semanticId = "history/artifacts";
  m_impl->artifactsTable->accessibleName = "Files from selected job";
  m_impl->artifactsTable->flexGrow = 1.f;
  m_impl->artifactsTable->setColumns({{"viewport", "Viewport", 110.f, 72.f, true, true},
                                      {"browser", "Browser", 145.f, 86.f, true, true},
                                      {"format", "Format", 115.f, 72.f, true, true},
                                      {"size", "Size", 92.f, 66.f, true, true},
                                      {"status", "Status", 100.f, 72.f, true, true},
                                      {"url", "URL", 260.f, 130.f, true, true},
                                      {"file", "File", 280.f, 150.f, true, true}});

  auto &buttons = emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 8.f);
  buttons.semanticId = "history/actions";
  buttons.wrap = true;
  buttons.flexShrink = 0.f;
  m_impl->openArtifact = &buttons.emplace<nuski::ui::Button>("Open Artifact");
  m_impl->openFolder = &buttons.emplace<nuski::ui::Button>("Open Containing Folder");
  m_impl->baseline = &buttons.emplace<nuski::ui::Button>("Set as Baseline");
  m_impl->retry = &buttons.emplace<nuski::ui::Button>("Retry Job");
  m_impl->cancel = &buttons.emplace<nuski::ui::Button>("Cancel Job", nuski::ui::ButtonVariant::Danger);
  m_impl->refresh = &buttons.emplace<nuski::ui::Button>("Refresh");
  const std::pair<nuski::ui::Button *, const char *> ids[] = {
      {m_impl->openArtifact, "history/openArtifact"}, {m_impl->openFolder, "history/openFolder"},
      {m_impl->baseline, "history/setBaseline"}, {m_impl->retry, "history/retry"},
      {m_impl->cancel, "history/cancel"}, {m_impl->refresh, "history/refresh"}};
  for (const auto &[button, id] : ids) {
    button->semanticId = id;
    button->flexShrink = 0.f;
  }
  m_impl->baseline->tooltip = "Select a successful original PNG, WebP, or AVIF file to use as the reference image. Portfolio-styled copies are intentionally excluded.";

  const nuski::WeakRef<HistoryView> weak(*this);
  m_impl->search->keep(m_impl->search->changed.connect(weak, [weak](HistoryView &self, const std::string &) {
    if (!self.m_impl->filling) self.refreshJobs();
  }));
  m_impl->statusFilter->keep(m_impl->statusFilter->changed.connect(weak, [weak](HistoryView &self, std::size_t) {
    if (!self.m_impl->filling) self.refreshJobs();
  }));
  m_impl->sourceFilter->keep(m_impl->sourceFilter->changed.connect(weak, [weak](HistoryView &self, std::size_t) {
    if (!self.m_impl->filling) self.refreshJobs();
  }));
  m_impl->jobsTable->keep(m_impl->jobsTable->selectionChanged.connect(weak, [weak](HistoryView &self, std::size_t row) {
    if (!self.m_impl->filling) self.m_impl->selectJob(row);
  }));
  m_impl->artifactsTable->keep(m_impl->artifactsTable->selectionChanged.connect(weak, [weak](HistoryView &self, std::size_t row) {
    if (row < self.m_impl->artifacts.size()) self.m_impl->selectedArtifactId = jsonStr(self.m_impl->artifacts[row], "id");
    self.m_impl->updateButtons();
    self.m_impl->host->requestRepaint();
  }));
  m_impl->artifactsTable->keep(m_impl->artifactsTable->rowActivated.connect(weak, [weak](HistoryView &self, std::size_t) {
    self.m_impl->resolveArtifact(false);
  }));
  m_impl->openArtifact->keep(m_impl->openArtifact->clicked.connect(weak, [weak](HistoryView &self) { self.m_impl->resolveArtifact(false); }));
  m_impl->openFolder->keep(m_impl->openFolder->clicked.connect(weak, [weak](HistoryView &self) { self.m_impl->resolveArtifact(true); }));
  m_impl->baseline->keep(m_impl->baseline->clicked.connect(weak, [weak](HistoryView &self) {
    Impl &impl = *self.m_impl;
    const JsonObj artifact = impl.selectedArtifact();
    const std::string artifactId = jsonStr(artifact, "id");
    if (!impl.artifactEligible(artifact) || artifactId.empty()) return;
    impl.host->agent().call("baseline.set", {{"artifactId", artifactId}},
        [weak](const JsonObj &) {
          weak.invoke([](HistoryView &view) {
            view.m_impl->host->setStatusMessage("Visual comparison baseline updated");
            view.m_impl->host->refreshBaselines();
          });
        },
        [weak](const std::string &message) {
          weak.invoke([&](HistoryView &view) { view.m_impl->host->showToast("Could not set baseline", message, nuski::ui::ToastSeverity::Error); });
        });
  }));
  m_impl->retry->keep(m_impl->retry->clicked.connect(weak, [weak](HistoryView &self) {
    const std::string id = self.m_impl->selectedJobId;
    if (id.empty()) return;
    self.m_impl->host->agent().call("job.retry", {{"jobId", id}},
        [weak](const JsonObj &) { weak.invoke([](HistoryView &view) { view.m_impl->host->refreshJobs(); }); },
        [weak](const std::string &message) {
          weak.invoke([&](HistoryView &view) { view.m_impl->host->showToast("Could not retry job", message, nuski::ui::ToastSeverity::Error); });
        });
  }));
  m_impl->cancel->keep(m_impl->cancel->clicked.connect(weak, [weak](HistoryView &self) {
    const std::string id = self.m_impl->selectedJobId;
    if (id.empty()) return;
    self.m_impl->host->agent().call("job.cancel", {{"jobId", id}}, {},
        [weak](const std::string &message) {
          weak.invoke([&](HistoryView &view) { view.m_impl->host->showToast("Could not cancel job", message, nuski::ui::ToastSeverity::Error); });
        });
  }));
  m_impl->refresh->keep(m_impl->refresh->clicked.connect(weak, [weak](HistoryView &self) { self.m_impl->host->refreshJobs(); }));

  m_impl->jobsTable->setRowKeyProvider([impl = m_impl.get()](std::size_t row) {
    return row < impl->filteredJobs.size() ? jsonStr(impl->filteredJobs[row], "id") : std::string{};
  });
  m_impl->artifactsTable->setRowKeyProvider([impl = m_impl.get()](std::size_t row) {
    return row < impl->artifacts.size() ? jsonStr(impl->artifacts[row], "id") : std::string{};
  });
  m_impl->updateButtons();
}

HistoryView::~HistoryView() = default;

void HistoryView::refreshJobs() {
  const std::string selected = m_impl->selectedJobId;
  const std::string search = Platform::trim(m_impl->search->text());
  const std::string status = m_impl->statusFilter->currentData();
  const std::string source = m_impl->sourceFilter->currentData();
  m_impl->filteredJobs.clear();
  std::vector<std::vector<std::string>> rows;
  for (const Json &value : m_impl->host->state().jobs) {
    JsonObj job = jsonValObj(value);
    if (job.empty()) continue;
    const std::string jobStatus = jsonStr(job, "status");
    const std::string jobSource = jsonStr(job, "source");
    const std::string haystack = jsonStr(job, "id") + " " + jsonStr(job, "error") + " " +
                                 jsonCompact(jsonObj(job, "request"));
    if (status != "all" && !status.empty() && jobStatus != status) continue;
    if (source != "all" && !source.empty() &&
        (source == "schedule" ? !Platform::startsWith(jobSource, "schedule") : jobSource != source)) {
      continue;
    }
    if (!search.empty() && !Platform::containsInsensitive(haystack, search)) continue;
    rows.push_back({historyDisplayTime(jsonStr(job, "createdAt")), jobStatus, jobSource,
                    std::to_string(jsonInt64(job, "completedArtifacts")),
                    std::to_string(jsonInt64(job, "failedArtifacts"))});
    m_impl->filteredJobs.push_back(std::move(job));
  }
  m_impl->filling = true;
  m_impl->jobsTable->setRows(std::move(rows));
  m_impl->filling = false;

  std::size_t select = nuski::ui::TableView::kNone;
  for (std::size_t i = 0; i < m_impl->filteredJobs.size(); ++i) {
    if (jsonStr(m_impl->filteredJobs[i], "id") == selected) select = i;
  }
  if (select == nuski::ui::TableView::kNone && !m_impl->filteredJobs.empty()) select = 0;
  if (select != nuski::ui::TableView::kNone) {
    m_impl->selectJob(select);
  } else {
    ++m_impl->loadSeq;
    m_impl->loadedJobId.clear();
    m_impl->selectedJobId.clear();
    m_impl->jobsTable->clearSelection();
    m_impl->setArtifacts({});
    m_impl->jobSummary->setText("Select a capture job to see its files and details.");
  }
  m_impl->updateButtons();
  m_impl->host->requestRepaint();
}

bool HistoryView::prepareScreenshotScene() {
  if (m_impl->filteredJobs.empty()) refreshJobs();
  if (m_impl->filteredJobs.empty()) return false;
  if (m_impl->jobsTable->selectedRow() != 0 ||
      m_impl->selectedJobId != jsonStr(m_impl->filteredJobs.front(), "id")) {
    m_impl->selectJob(0);
  }
  if (m_impl->jobsTable->selectedRow() != 0 || m_impl->loadedJobId != m_impl->selectedJobId ||
      m_impl->artifacts.empty()) return false;
  m_impl->artifactsTable->selectRow(0);
  m_impl->selectedArtifactId = jsonStr(m_impl->artifacts.front(), "id");
  m_impl->updateButtons();
  return m_impl->artifactsTable->selectedRow() == 0;
}

void HistoryView::saveLayoutState(AppSettings &settings) const {
  if (m_impl->split) settings.setDouble("ui/vNext/historySplit", static_cast<double>(m_impl->split->ratio()));
}

void HistoryView::restoreLayoutState(const AppSettings &settings) {
  if (m_impl->split && settings.contains("ui/vNext/historySplit")) {
    m_impl->split->setRatio(static_cast<float>(std::clamp(settings.getDouble("ui/vNext/historySplit", 0.62), 0.1, 0.9)));
  }
}

void HistoryView::resetLayoutState() {
  if (m_impl->split) m_impl->split->setRatio(0.62f);
}

} // namespace CyberSnapper::Gui
