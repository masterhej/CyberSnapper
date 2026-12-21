#include "gui/views/Views.h"

#include "core/PlatformUtil.h"

#include <nuski/ui/data_views.h>
#include <nuski/ui/rich_controls.h>
#include <nuski/ui/scroll_area.h>

#include <algorithm>
#include <charconv>
#include <filesystem>
#include <type_traits>

namespace CyberSnapper::Gui {
using namespace nuski::ui;

namespace ProfileFields {
std::function<void()> addViewportEditor(FlexBox &, std::vector<Viewport> &, std::function<void()>);
std::vector<SelectBox::Option> sceneOptions(const std::string &color);
} // namespace ProfileFields

namespace {
constexpr float kVerticalRatio = .72f;
constexpr float kColumnsRatio = .5f;
constexpr auto kVerticalKey = "ui/vNext/captureVertical";
constexpr auto kColumnsKey = "ui/vNext/captureColumns";

FlexBox &row(FlexBox &parent, const std::string &label = {}) {
  auto &line = parent.emplace<FlexBox>(Direction::Row, 7.f);
  line.align = Align::Center;
  line.accessibleName = label;
  if (!label.empty()) {
    auto &caption = line.emplace<Label>(label, 13.f, true);
    caption.preferred.width = 112;
    caption.flexShrink = 0;
  }
  return line;
}

Button &button(FlexBox &line, const std::string &label, std::function<void()> clicked,
               ButtonVariant variant = ButtonVariant::Tonal) {
  auto &control = line.emplace<Button>(label, variant);
  control.keep(control.clicked.connect(std::move(clicked)));
  control.flexShrink = 0;
  return control;
}

std::string taskLine(const JsonObj &task, int defaultPosition = 0, int defaultTotal = 0) {
  std::vector<std::string> parts;
  const int position = jsonInt(task, "position", defaultPosition);
  const int total = jsonInt(task, "totalTargets", defaultTotal);
  if (position > 0)
    parts.push_back(total > 0 ? std::to_string(position) + "/" + std::to_string(total)
                              : "Target " + std::to_string(position));
  auto stage = jsonStr(task, "stage");
  if (!stage.empty()) {
    if (jsonHas(task, "elapsedSeconds")) stage += " (" + std::to_string(jsonInt(task, "elapsedSeconds")) + " s)";
    parts.push_back(stage);
  }
  for (auto key : {"viewportName", "engine", "colorScheme", "url"}) {
    const auto value = jsonStr(task, key);
    if (!value.empty()) parts.push_back(value);
  }
  return Platform::join(parts, " · ");
}

std::vector<std::string> activeTaskLines(const JsonObj &event) {
  const int total = jsonInt(event, "totalTargets");
  std::vector<std::pair<int, std::string>> ordered;
  auto append = [&](const Json &item, int key = 0) {
    const auto task = jsonValObj(item);
    auto line = jsonValStr(item, taskLine(task, key, total));
    if (!line.empty()) ordered.emplace_back(key > 0 ? key : jsonInt(task, "position"), std::move(line));
  };

  // AppState indexes concurrent targets by their decimal position. JSON object
  // iteration alone would put target 10 before target 2.
  auto tasks = jsonObj(event, "tasks");
  if (tasks.empty()) tasks = jsonObj(event, "activeTasks");
  for (const auto &[key, item] : tasks) {
    int position = 0;
    const auto end = key.data() + key.size();
    const auto result = std::from_chars(key.data(), end, position);
    append(item, result.ec == std::errc{} && result.ptr == end ? position : 0);
  }
  if (ordered.empty())
    for (const auto &item : jsonArr(event, "activeTasks")) append(item);
  if (ordered.empty()) {
    if (const auto *detail = jsonFind(event, "detail")) append(*detail);
    if (ordered.empty() && jsonStr(event, "type") == "target_progress") append(event);
  }
  std::ranges::stable_sort(ordered, {}, &std::pair<int, std::string>::first);
  std::vector<std::string> lines;
  for (auto &entry : ordered) lines.push_back(std::move(entry.second));
  return lines;
}

std::string jobStatus(const JsonObj &event) {
  const auto type = jsonStr(event, "type");
  if (type == "job_started") return "running";
  if (type == "job_queued" || type == "job_preparing" || type == "job_cancelling" ||
      (type.starts_with("job_") && isTerminalJobStatus(type.substr(4)))) return type.substr(4);
  return jsonStr(event, "status", "running");
}
} // namespace

struct CaptureView::Impl {
  CaptureView &view;
  AppHost &host;
  AppState &state;
  CaptureProfile profile = defaultProfile();
  CaptureProfile saved = profile;
  bool m_loading = true;
  bool saving = false;
  bool submitting = false;
  std::size_t revision = 0;
  std::vector<std::function<void()>> loaders;
  Splitter *vertical = nullptr;
  Splitter *columns = nullptr;
  SelectBox *profiles = nullptr;
  SelectBox *source = nullptr;
  SelectBox *sets = nullptr;
  SelectBox *scene = nullptr;
  FlexBox *setRow = nullptr;
  FlexBox *elementRow = nullptr;
  FlexBox *details = nullptr;
  TextEdit *urls = nullptr;
  StyledLabel *dirty = nullptr;
  CheckBox *blockingEnabled = nullptr;
  std::map<std::string, CheckBox *> browsers;
  HelperBanner *plan = nullptr;
  Button *start = nullptr;
  Button *save = nullptr;
  Button *revert = nullptr;
  Button *saveAs = nullptr;
  Button *cancel = nullptr;
  Button *editSet = nullptr;
  Label *status = nullptr;
  ProgressBar *progress = nullptr;
  std::string progressJobId;
  TableView *jobs = nullptr;
  std::vector<std::string> jobIds;

  Impl(CaptureView &owner, AppHost &app) : view(owner), host(app), state(host.state()) {
    auto &header = row(view);
    header.flexShrink = 0;
    header.emplace<Label>("Capture", 21.f).flexGrow = 1;
    button(header, "Open Output Folder", [this] { openOutput(); }).semanticId = "openCaptureOutput";

    vertical = &view.emplace<Splitter>(Direction::Column, kVerticalRatio);
    vertical->semanticId = "captureVertical";
    vertical->flexGrow = 1;
    vertical->preferred.height = 1;
    vertical->minFirst = 105;
    vertical->minSecond = 166;
    auto &scroll = vertical->emplace<ScrollArea>();
    scroll.semanticId = "captureSettingsScroll";
    columns = &scroll.emplace<Splitter>(Direction::Row, kColumnsRatio);
    columns->semanticId = "captureColumns";
    columns->minPaneSize = 365;
    auto &left = columns->emplace<FlexBox>(Direction::Column, 8.f, 2.f);
    auto &right = columns->emplace<FlexBox>(Direction::Column, 8.f, 2.f);
    buildTargets(left);
    buildOutput(right);
    buildPreparation(right);
    buildComparison(right);
    plan = &right.emplace<HelperBanner>();
    plan->semanticId = "capturePlan";
    buildJobs();
    buildFooter();
    view.keep(state.connectionChanged.connect([this] { updatePlan(); }));
  }

  nuski::WeakRef<Impl> weak() { return nuski::WeakRef<Impl>(view, *this); }

  void openOutput() {
    const auto root = state.activeProjectRoot();
    if (root.empty()) return host.showMessage("Open Output Folder", "Select a project first.");
    const auto path = std::filesystem::path(std::u8string(root.begin(), root.end())) / "captures";
    std::error_code ec;
    std::filesystem::create_directories(path, ec);
    std::string message;
    if (ec || !Platform::openDesktopPath(path, &message))
      host.showMessage("Cannot open output folder", ec ? ec.message() : message);
  }

  // Bind controls to stable members of the draft. Loading never triggers edits.
  void changed() {
    if (m_loading) return;
    ++revision;
    state.profileDirty = true;
    updatePlan();
  }

  SelectBox &choice(FlexBox &line, std::string &field, std::vector<SelectBox::Option> options) {
    auto &select = line.emplace<SelectBox>(std::move(options));
    select.accessibleName = line.accessibleName;
    select.flexGrow = 1;
    loaders.emplace_back([&select, &field] { select.selectData(field); });
    select.keep(select.changed.connect([this, &select, &field](std::size_t) {
      if (m_loading) return;
      field = select.currentData();
      changed();
    }));
    return select;
  }

  CheckBox &toggle(FlexBox &line, const std::string &label, bool &field) {
    auto &box = line.emplace<CheckBox>(label);
    loaders.emplace_back([&box, &field] { box.setChecked(field); });
    box.keep(box.toggled.connect([this, &field](bool value) {
      if (m_loading) return;
      field = value;
      changed();
    }));
    return box;
  }

  CheckBox &option(FlexBox &line, const std::string &caption, const std::string &key,
                   std::vector<std::string> &items) {
    auto &check = line.emplace<CheckBox>(caption);
    loaders.emplace_back([&items, &check, key] { check.setChecked(std::ranges::find(items, key) != items.end()); });
    check.keep(check.toggled.connect([this, &items, key](bool checked) {
      if (m_loading) return;
      if (!checked) std::erase(items, key);
      else if (std::ranges::find(items, key) == items.end()) items.push_back(key);
      changed();
    }));
    return check;
  }

  template<class T>
  void input(FlexBox &line, T &field, const std::string &placeholder) {
    auto &edit = line.emplace<LineEdit>();
    edit.accessibleName = line.accessibleName;
    edit.flexGrow = 1;
    edit.placeholder = placeholder;
    loaders.emplace_back([&edit, &field] {
      if constexpr (std::is_same_v<T, std::string>) edit.setText(field);
      else edit.setText(Platform::join(field, ", "));
    });
    edit.keep(edit.changed.connect([this, &field](const std::string &text) {
      if (m_loading) return;
      if constexpr (std::is_same_v<T, std::string>) field = text;
      else field = parseCommaList(text);
      changed();
    }));
  }

  template<class T>
  void number(FlexBox &parent, const std::string &caption, T &field, int min, int max, int scale = 1) {
    auto &column = parent.emplace<FlexBox>(Direction::Column, 3.f);
    column.flexGrow = 1;
    auto &label = column.emplace<Label>(caption, 12.f, true);
    label.allowElide = true;
    const bool decimal = std::is_floating_point_v<T>;
    auto &spin = column.emplace<SpinBox>(min, max, field * scale, decimal ? .1 : 1, decimal ? 2 : 0);
    spin.accessibleName = caption;
    loaders.emplace_back([&spin, &field, scale] { spin.setValue(field * scale); });
    spin.keep(spin.valueChanged.connect([this, &field, scale](double value) {
      if (m_loading) return;
      field = static_cast<T>(value / scale);
      changed();
    }));
  }

  void buildTargets(FlexBox &parent) {
    auto &targets = parent.emplace<CardBox>("Targets").body;
    auto &line = row(targets, "Profile");
    profiles = &line.emplace<SelectBox>();
    profiles->accessibleName = "Profile";
    profiles->flexGrow = 1;
    profiles->keep(profiles->changed.connect([this](std::size_t) { switchProfile(); }));
    button(line, "Manage…", [this] { host.openProfileManager(toJson(profile)); });
    dirty = &line.emplace<StyledLabel>("Saved", 12.f);
    dirty->flexShrink = 0;
    source = &row(targets, "Target source").emplace<SelectBox>();
    source->accessibleName = "Target source";
    source->flexGrow = 1;
    source->addOption("URLs", "urls");
    source->addOption("Target set", "targetSet");
    source->keep(source->changed.connect([this](std::size_t) { updatePlan(); }));
    setRow = &row(targets, "Target set");
    sets = &setRow->emplace<SelectBox>();
    sets->accessibleName = "Target set";
    sets->flexGrow = 1;
    sets->keep(sets->changed.connect([this](std::size_t) { updatePlan(); }));
    editSet = &button(*setRow, "Edit Set…", [this] { host.openTargetSet(sets->currentData()); });
    urls = &targets.emplace<TextEdit>();
    urls->accessibleName = "URLs";
    urls->placeholder = "Enter one website URL per line";
    urls->preferred.height = 112;
    urls->keep(urls->changed.connect([this](const std::string &) { updatePlan(); }));
    choice(row(targets, "Capture mode"), profile.captureMode,
           {{"Full page", "fullPage", {}}, {"Viewport", "viewport", {}}, {"Element", "element", {}}});
    elementRow = &row(targets, "Element selector");
    input(*elementRow, profile.elementSelector, "CSS selector");
    loaders.push_back(ProfileFields::addViewportEditor(parent.emplace<CardBox>("Viewports").body,
                                                       profile.viewports, [this] { changed(); }));
  }

  void buildOutput(FlexBox &parent) {
    auto &output = parent.emplace<CardBox>("Output").body;
    auto &engines = row(output);
    browsers["chromium"] = &option(engines, "Chromium", "chromium", profile.engines);
    browsers["firefox"] = &option(engines, "Firefox", "firefox", profile.engines);
    browsers["webkit"] = &option(engines, "WebKit", "webkit", profile.engines);
    auto &formats = row(output);
    for (const auto caption : {"PNG", "WebP", "AVIF", "PDF"})
      option(formats, caption, Platform::toLowerAscii(caption), profile.formats);
    auto &style = row(output, "Portfolio style");
    scene = &style.emplace<SelectBox>();
    scene->accessibleName = "Portfolio style";
    scene->semanticId = "presentationScene";
    scene->flexGrow = 1;
    loaders.emplace_back([this] {
      const auto &p = profile.presentation;
      scene->setOptions(ProfileFields::sceneOptions(p.solidColor));
      scene->selectData(p.enabled ? p.scene : "off");
    });
    scene->keep(scene->changed.connect([this](std::size_t) {
      if (m_loading) return;
      auto &p = profile.presentation;
      p.enabled = scene->currentData() != "off";
      if (p.enabled) p.scene = scene->currentData();
      changed();
    }));
    button(style, "Customize…", [this] { host.openProfileManager(toJson(profile), "presentation"); });
    choice(row(output, "Website theme"), profile.colorScheme,
           {{"Light", "light", {}}, {"Dark", "dark", {}}, {"Both", "both", {}}}).semanticId = "captureColorScheme";
  }

  void buildPreparation(FlexBox &parent) {
    auto &prep = parent.emplace<CardBox>("Page preparation").body;
    auto &delays = row(prep);
    number(delays, "After load (s)", profile.initialDelay, 0, 300);
    number(delays, "After scroll (s)", profile.scrollDelay, 0, 300);
    number(delays, "Before capture (s)", profile.finalDelay, 0, 300);
    auto &parallel = row(prep, "Parallel pages");
    auto &spin = parallel.emplace<SpinBox>(1, 10, 1);
    spin.accessibleName = "Parallel pages";
    spin.flexGrow = 1;
    loaders.emplace_back([this, &spin] { spin.setValue(profile.concurrency); });
    spin.keep(spin.valueChanged.connect([this](double value) {
      if (m_loading) return;
      profile.concurrency = static_cast<int>(value);
      changed();
    }));
    auto &blocking = row(prep);
    blockingEnabled = &toggle(blocking, "Remove cookie banners", profile.contentBlocking.enabled);
    blockingEnabled->flexGrow = 1;
    button(blocking, "Configure…", [this] {
      host.openContentBlockingDialog(view.currentContentBlockingDraft(),
          [owner = weak(), project = state.projectId, id = profile.id](const JsonObj &draft) {
            owner.invoke([&](Impl &self) {
              if (project == self.state.projectId && id == self.profile.id)
                self.view.setContentBlockingDraft(draft);
            });
          });
    });
    input(row(prep, "Wait for element"), profile.waitForSelector, "CSS selector");
    input(row(prep, "Hide elements"), profile.hideSelectors, "Comma-separated CSS selectors");
  }

  void buildComparison(FlexBox &parent) {
    auto &card = parent.emplace<CardBox>("Optional change monitoring").body;
    toggle(card, "Compare future captures with a saved baseline", profile.comparisonEnabled)
        .semanticId = "captureComparisonToggle";
    details = &card.emplace<FlexBox>(Direction::Column, 6.f);
    details->semanticId = "captureComparisonDetails";
    details->visible = false;
    auto &thresholds = row(*details);
    number(thresholds, "Pixel sensitivity (%)", profile.pixelThreshold, 0, 100, 100);
    number(thresholds, "Allowed difference (%)", profile.mismatchThreshold, 0, 100, 100);
    details->emplace<Label>("Hide dynamic elements", 13.f, true);
    input(row(*details), profile.comparisonIgnoreSelectors, "Comma-separated CSS selectors");
  }

  void buildJobs() {
    auto &panel = vertical->emplace<CardBox>("Active jobs").body;
    panel.flexGrow = 1;
    jobs = &panel.emplace<TableView>();
    jobs->flexGrow = 1;
    jobs->preferred.height = 66;
    jobs->setColumns({{"id", "Job", 300, 120, false}, {"status", "Status", 126, 85, false},
                      {"completed", "Completed", 120, 90, false}, {"failed", "Failed", 96, 70, false},
                      {"source", "Source", 120, 80, false}});
    auto &actions = row(panel);
    actions.flexShrink = 0;
    actions.justify = Justify::End;
    cancel = &button(actions, "Cancel Selected Job", [this] { cancelJob(); });
    cancel->states.enabled = false;
    jobs->keep(jobs->selectionChanged.connect([this](std::size_t index) {
      cancel->states.enabled = index < jobIds.size();
    }));
    vertical->setSecondVisible(false);
  }

  void buildFooter() {
    auto &pinned = view.emplace<FlexBox>(Direction::Column, 6.f);
    pinned.flexShrink = 0;
    auto &footer = row(pinned);
    start = &button(footer, "Start Capture", [this] { submitCapture(); }, ButtonVariant::Primary);
    start->semanticId = "primaryAction";
    save = &button(footer, "Save Profile", [this] { saveCurrentProfile(profile); });
    revert = &button(footer, "Revert", [this] {
      if (!state.findProfile(profile.id).empty()) return load(saved);
      state.profileDirty = false;
      view.refreshProfiles();
    }, ButtonVariant::Ghost);
    saveAs = &button(footer, "Save As…", [this] { saveProfileAs(); });
    status = &footer.emplace<Label>("Ready", 13.f, true);
    status->semanticId = "captureStatus";
    status->wordWrap = true;
    status->flexGrow = 1;
    status->preferred.width = 120;
    progress = &pinned.emplace<ProgressBar>();
    progress->semanticId = "captureProgress";
    progress->preferred.height = 10;
    progress->flexShrink = 0;
    progress->reducedMotion = host.headlessScreenshotMode();
  }

  bool targetSetMode() const { return source->currentData() == "targetSet"; }

  void updatePlan() {
    if (m_loading) return;
    // A saved profile may include a missing engine. Allow it to be unchecked.
    for (const auto &[engine, box] : browsers)
      box->states.enabled = state.installedBrowsers.contains(engine) || box->states.checked;
    setRow->visible = targetSetMode();
    editSet->states.enabled = !sets->currentData().empty();
    urls->visible = !setRow->visible;
    elementRow->visible = profile.captureMode == "element";
    details->visible = profile.comparisonEnabled;
    dirty->setText(state.profileDirty ? "Unsaved" : "Saved");
    dirty->setTone(state.profileDirty ? StyledLabel::Tone::Warning : StyledLabel::Tone::Secondary);
    const auto result = state.computeCapturePlan(toJson(profile), targetSetMode(), sets->currentData(), urls->text());
    plan->setText(result.valid() ? result.summary : result.errors.front());
    plan->tooltip = Platform::join(result.errors, "\n");
    const bool connected = state.connected && !state.projectId.empty();
    start->states.enabled = connected && !submitting && result.valid();
    save->states.enabled = connected && state.profileDirty && !saving;
    saveAs->states.enabled = connected && !saving;
    revert->states.enabled = state.profileDirty && !saving;
    profiles->states.enabled = !saving && profiles->count() > 0;
    host.requestRepaint();
  }

  void load(CaptureProfile value) {
    m_loading = true;
    ++revision;
    profile = std::move(value);
    profile.name = Platform::trim(profile.name);
    if (profile.name.empty()) profile.name = "Default";
    saved = profile;
    state.loadedProfileId = profile.id;
    state.profileDirty = false;
    profiles->selectData(profile.id);
    for (const auto &fill : loaders) fill();
    m_loading = false;
    updatePlan();
  }

  void switchProfile() {
    if (m_loading || profiles->currentData() == profile.id) return;
    const auto id = profiles->currentData();
    auto select = [owner = weak(), id, project = state.projectId] {
      owner.invoke([&](Impl &self) {
        if (self.state.projectId != project) return;
        if (self.state.findProfile(id).empty()) return;
        self.state.profileDirty = false;
        self.state.loadedProfileId = id;
        self.view.refreshProfiles();
      });
    };
    if (!state.profileDirty) return select();
    m_loading = true;
    profiles->selectData(profile.id);
    m_loading = false;
    host.showConfirm("Unsaved profile", "Discard changes to “" + profile.name + "” and switch profiles?",
                     "Discard changes", std::move(select), true);
  }

  void saveProfileAs() {
    host.showTextInput("Save profile as", "Profile name", profile.name + " copy",
        [owner = weak(), project = state.projectId](const std::string &name) {
          owner.invoke([&](Impl &self) {
            if (self.state.projectId != project) return;
            auto draft = self.profile;
            draft.name = Platform::trim(name);
            draft.id = newId();
            self.saveCurrentProfile(draft);
          });
        });
  }

  void saveCurrentProfile(const CaptureProfile &draft) {
    if (saving) return;
    if (Platform::trim(draft.name).empty() || draft.engines.empty() || draft.formats.empty() ||
        !std::ranges::any_of(draft.viewports, &Viewport::enabled))
      return host.showMessage("Save profile", "Choose a name, an enabled viewport, a browser and an output format.");
    saving = true;
    updatePlan();
    const auto data = toJson(draft);
    host.agent().call("profile.save", {{"projectId", state.projectId}, {"profile", data}},
        [owner = weak(), project = state.projectId, version = revision, data](const JsonObj &result) {
          owner.invoke([&](Impl &self) {
            if (self.state.projectId != project) return;
            self.saving = false;
            auto savedData = jsonObj(result, "profile");
            if (savedData.empty()) savedData = data;
            if (self.revision == version) self.load(profileFromJson(savedData));
            else if (self.profile.id == jsonStr(savedData, "id")) self.saved = profileFromJson(savedData);
            self.updatePlan();
            self.host.refreshProfiles();
          });
        }, [owner = weak(), project = state.projectId](const std::string &error) {
          owner.invoke([&](Impl &self) {
            if (self.state.projectId != project) return;
            self.saving = false;
            self.updatePlan();
            self.host.showMessage("Cannot save profile", error);
          });
        });
  }

  void submitCapture() {
    if (submitting) return;
    const auto draft = toJson(profile);
    const auto result = state.computeCapturePlan(draft, targetSetMode(), sets->currentData(), urls->text());
    if (!result.valid()) return host.showMessage("Capture", Platform::join(result.errors, "\n"));
    JsonObj params{{"projectId", state.projectId}, {"profileId", profile.id},
                   {"profile", draft}, {"source", "gui"}};
    if (targetSetMode()) params["targetSetId"] = sets->currentData();
    else {
      JsonArr addresses;
      for (const auto &line : Platform::splitLines(urls->text())) {
        const auto trimmed = Platform::trim(line);
        if (!trimmed.empty()) addresses.emplace_back(normalizeCaptureUrl(trimmed));
      }
      params["urls"] = std::move(addresses);
    }
    submitting = true;
    updatePlan();
    host.agent().call("job.submit", params, [owner = weak(), project = state.projectId](const JsonObj &reply) {
      owner.invoke([&](Impl &self) {
        if (self.state.projectId != project) return;
        self.submitting = false;
        self.state.latestCaptureJobId = jsonStr(reply, "jobId");
        self.view.applyCaptureEventUi(self.state.latestCaptureJobId);
        self.updatePlan();
        self.host.refreshJobs();
      });
    }, [owner = weak(), project = state.projectId](const std::string &error) {
      owner.invoke([&](Impl &self) {
        if (self.state.projectId != project) return;
        self.submitting = false;
        self.updatePlan();
        self.host.showMessage("Cannot start capture", error);
      });
    });
  }

  void cancelJob() {
    const auto selected = jobs->selectedRow();
    if (selected >= jobIds.size()) return;
    host.agent().call("job.cancel", {{"jobId", jobIds[selected]}}, [owner = weak()](const JsonObj &) {
      owner.invoke([](Impl &self) { self.host.refreshJobs(); });
    }, [owner = weak()](const std::string &error) {
      owner.invoke([&](Impl &self) { self.host.showMessage("Cannot cancel job", error); });
    });
  }

  void resetProgress() {
    progress->setIndeterminate(false);
    progress->setProgress(0.f);
  }

  void showProgress(const JsonObj &event) {
    if (progressJobId.empty()) {
      resetProgress();
      status->accessibleName = "Ready";
      status->tooltip.clear();
      return;
    }
    const auto current = jobStatus(event);
    const bool stopped = current == "failed" || current == "cancelled" || current == "interrupted";
    const bool terminal = stopped || isTerminalJobStatus(current);
    const auto done = std::int64_t(jsonInt(event, "completed", jsonInt(event, "completedArtifacts"))) +
                      jsonInt(event, "failed", jsonInt(event, "failedArtifacts"));
    auto total = jsonInt64(event, "totalArtifacts");
    // Reconnected JobRecords contain final counts but no planned total.
    if (total <= 0 && (current == "succeeded" || current == "partial")) total = done;
    if (stopped) {
      resetProgress();
    } else {
      progress->setIndeterminate(!terminal && total <= 0);
      progress->setProgress(total > 0 ? std::clamp(float(done) / total, 0.f, 1.f) : 0.f);
    }
    std::string summary = "Capture " + current;
    if (total > 0) summary += " · " + std::to_string(done) + "/" + std::to_string(total);
    auto message = jsonStr(event, "message");
    if (message.empty()) message = jsonStr(event, "error");
    if (!message.empty()) summary += " · " + message;
    const auto lines = terminal ? std::vector<std::string>{} : activeTaskLines(event);
    status->accessibleName = lines.empty() ? summary : summary + "\n" + lines.front();
    status->tooltip = lines.empty() ? summary : summary + "\n" + Platform::join(lines, "\n");
  }
};

CaptureView::CaptureView(AppHost &host)
    : FlexBox(Direction::Column, 8.f, 10.f), m_impl(std::make_unique<Impl>(*this, host)) {
  semanticId = "capturePage";
  refreshProfiles();
  refreshTargetSets();
  refreshBrowserStates();
  refreshJobs();
}

CaptureView::~CaptureView() = default;

void CaptureView::refreshProfiles() {
  auto &ui = *m_impl;
  ui.m_loading = true;
  std::vector<SelectBox::Option> options;
  for (const auto &item : ui.state.profiles) {
    const auto data = jsonValObj(item);
    const auto name = Platform::trim(jsonStr(data, "name"));
    options.push_back({name.empty() ? "Default" : name, jsonStr(data, "id"), {}});
  }
  ui.profiles->setOptions(std::move(options));
  if (ui.state.profileDirty && ui.state.loadedProfileId == ui.profile.id) {
    // Keep the draft identifiable if its saved profile was removed elsewhere.
    if (!ui.profiles->findData(ui.profile.id))
      ui.profiles->addOption(ui.profile.name + " (removed)", ui.profile.id);
    ui.profiles->selectData(ui.profile.id);
    ui.m_loading = false;
    ui.updatePlan();
    return;
  }
  auto data = ui.state.findProfile(ui.state.loadedProfileId);
  if (data.empty()) data = ui.state.findProfile("default");
  if (data.empty() && !ui.state.profiles.empty()) data = jsonValObj(ui.state.profiles.front());
  ui.load(data.empty() ? defaultProfile() : profileFromJson(data));
}

void CaptureView::refreshTargetSets() {
  auto &ui = *m_impl;
  ui.m_loading = true;
  const auto id = ui.sets->currentData();
  std::vector<SelectBox::Option> options;
  for (const auto &item : ui.state.targetSets) {
    auto set = jsonValObj(item);
    options.push_back({jsonStr(set, "name"), jsonStr(set, "id"), {}});
  }
  ui.sets->setOptions(std::move(options));
  if (!id.empty()) ui.sets->selectData(id);
  ui.m_loading = false;
  ui.updatePlan();
}

void CaptureView::refreshBrowserStates() {
  auto &ui = *m_impl;
  for (const auto &[engine, box] : ui.browsers) {
    const bool ready = ui.state.installedBrowsers.contains(engine);
    box->tooltip = ready ? "Ready" : "Install or verify this browser in Settings.";
  }
  ui.updatePlan();
}

void CaptureView::refreshJobs() {
  auto &ui = *m_impl;
  const auto selected = ui.jobs->selectedRow();
  const auto previous = selected < ui.jobIds.size() ? ui.jobIds[selected] : std::string{};
  std::vector<std::vector<std::string>> rows;
  ui.jobIds.clear();
  auto append = [&](const std::string &id, const JsonObj &record, const JsonObj &event) {
    if (id.empty() || jsonStr(record, "projectId", ui.state.projectId) != ui.state.projectId ||
        jsonStr(event, "projectId", ui.state.projectId) != ui.state.projectId) return;
    const auto current = event.empty() ? jsonStr(record, "status") : jobStatus(event);
    // Either source may finish first. Prefer a terminal event for its message
    // and planned total, but never let a stale running event mask a final record.
    if (isTerminalJobStatus(current)) {
      if (id == ui.progressJobId) ui.showProgress(event.empty() ? record : event);
      return;
    }
    if (isTerminalJobStatus(jsonStr(record, "status"))) {
      if (id == ui.progressJobId) ui.showProgress(record);
      return;
    }
    ui.jobIds.push_back(id);
    rows.push_back({id, current, std::to_string(jsonInt(event, "completed", jsonInt(record, "completedArtifacts"))),
                    std::to_string(jsonInt(event, "failed", jsonInt(record, "failedArtifacts"))),
                    jsonStr(record, "source", jsonStr(event, "source"))});
  };
  std::set<std::string> known;
  for (const auto &item : ui.state.jobs) {
    const auto record = jsonValObj(item);
    const auto id = jsonStr(record, "id");
    known.insert(id);
    const auto event = ui.state.captureEvents.find(id);
    if (event == ui.state.captureEvents.end()) append(id, record, {});
    else append(id, record, event->second);
  }
  for (const auto &[id, event] : ui.state.captureEvents)
    if (!known.contains(id)) append(id, {}, event);
  ui.jobs->setRows(std::move(rows));
  const auto it = std::ranges::find(ui.jobIds, previous);
  if (it == ui.jobIds.end()) ui.jobs->clearSelection();
  else ui.jobs->selectRow(it - ui.jobIds.begin());
  ui.cancel->states.enabled = it != ui.jobIds.end();
  ui.vertical->setSecondVisible(!ui.jobIds.empty());
  ui.host.requestRepaint();
}

void CaptureView::applyCaptureEventUi(const std::string &id) {
  auto &ui = *m_impl;
  const auto event = ui.state.captureEvents.find(id);
  if (event != ui.state.captureEvents.end() &&
      jsonStr(event->second, "projectId", ui.state.projectId) != ui.state.projectId) return;
  ui.progressJobId = id;
  if (event != ui.state.captureEvents.end()) ui.showProgress(event->second);
  else ui.showProgress({{"status", "queued"}});
  refreshJobs();
}

void CaptureView::resetForProjectChange() {
  auto &ui = *m_impl;
  ui.m_loading = true;
  ui.saving = ui.submitting = false;
  ui.profiles->clearOptions();
  ui.sets->clearOptions();
  ui.source->selectData("urls");
  ui.urls->setText("");
  ui.jobIds.clear();
  ui.jobs->setRows({});
  ui.cancel->states.enabled = false;
  ui.vertical->setSecondVisible(false);
  ui.progressJobId.clear();
  ui.showProgress({});
  ui.load(defaultProfile());
}

void CaptureView::seedUrlsIfEmpty(const std::string &text) {
  if (Platform::trim(m_impl->urls->text()).empty()) m_impl->urls->setText(text);
}

bool CaptureView::hasProfilesAndViewports() const {
  return m_impl->profiles->count() > 0 && !m_impl->profile.viewports.empty();
}

bool CaptureView::isReadyForScreenshot() const {
  return hasProfilesAndViewports() && !m_impl->m_loading && !m_impl->state.projectId.empty();
}

JsonObj CaptureView::currentProfileDraft() const { return toJson(m_impl->profile); }

JsonObj CaptureView::currentContentBlockingDraft() const {
  return jsonObj(currentProfileDraft(), "contentBlocking");
}

void CaptureView::setContentBlockingDraft(const JsonObj &settings) {
  auto &ui = *m_impl;
  if (settings == currentContentBlockingDraft()) return;
  ui.profile.contentBlocking = profileFromJson({{"contentBlocking", settings}}).contentBlocking;
  ui.m_loading = true;
  ui.blockingEnabled->setChecked(ui.profile.contentBlocking.enabled);
  ui.m_loading = false;
  ui.changed();
}

void CaptureView::saveLayoutState(AppSettings &settings) const {
  settings.setDouble(kVerticalKey, m_impl->vertical->ratio());
  settings.setDouble(kColumnsKey, m_impl->columns->ratio());
}

void CaptureView::restoreLayoutState(const AppSettings &settings) {
  m_impl->vertical->setRatio(static_cast<float>(settings.getDouble(kVerticalKey, kVerticalRatio)));
  m_impl->columns->setRatio(static_cast<float>(settings.getDouble(kColumnsKey, kColumnsRatio)));
}

void CaptureView::resetLayoutState() {
  m_impl->vertical->setRatio(kVerticalRatio);
  m_impl->columns->setRatio(kColumnsRatio);
}

} // namespace CyberSnapper::Gui
