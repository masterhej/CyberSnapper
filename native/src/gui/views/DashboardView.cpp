#include "gui/views/Views.h"

#include "core/TimeUtil.h"

#include <nuski/ui/data_views.h>
#include <nuski/ui/desktop_controls.h>

#include <algorithm>
#include <string>
#include <vector>

namespace CyberSnapper::Gui {

namespace {

std::string displayStatus(std::string status) {
  for (char &c : status) if (c == '_') c = ' ';
  return status;
}

std::string dashboardTarget(const JsonObj &review) {
  const std::string target = jsonStr(review, "targetName");
  return target.empty() ? jsonStr(review, "url") : target;
}

} // namespace

struct DashboardView::Impl {
  explicit Impl(AppHost &host) : host(&host) {}

  AppHost *host;
  MetricCard *needsReview = nullptr;
  MetricCard *failedRuns = nullptr;
  MetricCard *activeJobs = nullptr;
  MetricCard *nextSchedule = nullptr;
  nuski::ui::TableView *reviewTable = nullptr;
  nuski::ui::TableView *recentTable = nullptr;
  nuski::ui::Button *openReview = nullptr;
  nuski::ui::Button *newCapture = nullptr;
  std::vector<JsonObj> reviews;
  std::vector<JsonObj> jobs;
};

DashboardView::DashboardView(AppHost &host)
    : nuski::ui::FlexBox(nuski::ui::Direction::Column, 10.f, 12.f),
      m_impl(std::make_unique<Impl>(host)) {
  semanticId = "dashboardPage";
  accessibleName = "Project dashboard";

  auto &heading = emplace<nuski::ui::Label>("Project dashboard", 22.f);
  heading.semanticId = "dashboard/title";
  heading.flexShrink = 0.f;

  auto &helper = emplace<HelperBanner>(
      "See what needs attention, start a saved capture, and continue where you left off.");
  helper.semanticId = "dashboard/helper";
  helper.flexShrink = 0.f;

  auto &cards = emplace<nuski::ui::GridBox>(
      std::vector<nuski::ui::GridTrack>{nuski::ui::GridTrack::fr(1.f), nuski::ui::GridTrack::fr(1.f),
                                        nuski::ui::GridTrack::fr(1.f), nuski::ui::GridTrack::fr(1.f)},
      10.f);
  cards.semanticId = "dashboard/metrics";
  cards.flexShrink = 0.f;
  m_impl->needsReview = &cards.emplace<MetricCard>(
      "Needs review", "Unreviewed changes, missing baselines, and comparison errors",
      "dashboard/metric/needsReview");
  m_impl->failedRuns = &cards.emplace<MetricCard>(
      "Failed or partial", "Runs needing attention during the last seven days",
      "dashboard/metric/failedRuns");
  m_impl->activeJobs = &cards.emplace<MetricCard>(
      "Active jobs", "Queued, preparing, running, or cancelling", "dashboard/metric/activeJobs");
  m_impl->nextSchedule = &cards.emplace<MetricCard>(
      "Next schedule", "The next enabled scheduled capture", "dashboard/metric/nextSchedule");
  for (MetricCard *card : {m_impl->needsReview, m_impl->failedRuns, m_impl->activeJobs, m_impl->nextSchedule}) {
    card->flexGrow = 1.f;
    card->minSize.width = 0.f;
  }

  auto &split = emplace<nuski::ui::Splitter>(nuski::ui::Direction::Row, 0.58f);
  split.semanticId = "dashboard/split";
  split.accessibleName = "Dashboard review and recent runs";
  split.minPaneSize = 260.f;
  split.flexGrow = 1.f;

  auto &reviewCard = split.emplace<CardBox>("Review queue");
  reviewCard.semanticId = "dashboard/reviewQueue";
  m_impl->reviewTable = &reviewCard.body.emplace<nuski::ui::TableView>();
  m_impl->reviewTable->semanticId = "dashboard/reviewTable";
  m_impl->reviewTable->accessibleName = "Review queue";
  m_impl->reviewTable->flexGrow = 1.f;
  m_impl->reviewTable->setColumns({{"target", "Target", 260.f, 120.f, true, true},
                                   {"result", "Result", 130.f, 82.f, true, true},
                                   {"captured", "Captured", 150.f, 100.f, true, true}});
  auto &reviewActions = reviewCard.body.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 8.f);
  reviewActions.flexShrink = 0.f;
  m_impl->openReview = &reviewActions.emplace<nuski::ui::Button>("Open Review Inbox", nuski::ui::ButtonVariant::Tonal);
  m_impl->openReview->semanticId = "dashboard/openReviewInbox";
  m_impl->openReview->flexShrink = 0.f;

  auto &recentCard = split.emplace<CardBox>("Recent runs");
  recentCard.semanticId = "dashboard/recentRuns";
  m_impl->recentTable = &recentCard.body.emplace<nuski::ui::TableView>();
  m_impl->recentTable->semanticId = "dashboard/recentTable";
  m_impl->recentTable->accessibleName = "Recent runs";
  m_impl->recentTable->flexGrow = 1.f;
  m_impl->recentTable->setColumns({{"created", "Created", 170.f, 110.f, true, true},
                                   {"status", "Status", 120.f, 76.f, true, true},
                                   {"files", "Files", 72.f, 54.f, true, true}});
  auto &recentActions = recentCard.body.emplace<nuski::ui::FlexBox>(nuski::ui::Direction::Row, 8.f);
  recentActions.flexShrink = 0.f;
  m_impl->newCapture = &recentActions.emplace<nuski::ui::Button>("New Capture", nuski::ui::ButtonVariant::Primary);
  m_impl->newCapture->semanticId = "dashboard/newCapture";
  m_impl->newCapture->flexShrink = 0.f;

  const nuski::WeakRef<DashboardView> weak(*this);
  m_impl->openReview->keep(m_impl->openReview->clicked.connect(weak, [weak](DashboardView &self) {
    self.m_impl->host->navigateToTab(2);
  }));
  m_impl->newCapture->keep(m_impl->newCapture->clicked.connect(weak, [weak](DashboardView &self) {
    self.m_impl->host->navigateToTab(1);
  }));
  m_impl->reviewTable->keep(m_impl->reviewTable->rowActivated.connect(weak, [weak](DashboardView &self, std::size_t row) {
    if (row >= self.m_impl->reviews.size()) return;
    const std::string id = jsonStr(self.m_impl->reviews[row], "id");
    if (!id.empty()) self.m_impl->host->openReviewComparison(id);
  }));
  m_impl->reviewTable->setRowKeyProvider([impl = m_impl.get()](std::size_t row) {
    return row < impl->reviews.size() ? jsonStr(impl->reviews[row], "id") : std::string{};
  });
  m_impl->recentTable->setRowKeyProvider([impl = m_impl.get()](std::size_t row) {
    return row < impl->jobs.size() ? jsonStr(impl->jobs[row], "id") : std::string{};
  });

  refreshFromState();
}

DashboardView::~DashboardView() = default;

void DashboardView::refreshFromState() {
  const JsonObj dashboard = m_impl->host->state().dashboard;
  m_impl->needsReview->setValue(std::to_string(jsonInt64(dashboard, "needsReview")));
  m_impl->failedRuns->setValue(std::to_string(jsonInt64(dashboard, "failedRuns")));
  m_impl->activeJobs->setValue(std::to_string(jsonInt64(dashboard, "activeJobs")));
  const JsonObj next = jsonObj(dashboard, "nextSchedule");
  m_impl->nextSchedule->setValue(next.empty() ? "None" : jsonStr(next, "name") + "\n" +
                                                            formatLocalDisplay(jsonStr(next, "nextRun")));

  m_impl->reviews.clear();
  std::vector<std::vector<std::string>> reviewRows;
  for (const Json &value : jsonArr(dashboard, "recentReviews")) {
    JsonObj review = jsonValObj(value);
    if (review.empty()) continue;
    reviewRows.push_back({dashboardTarget(review), displayStatus(jsonStr(review, "status")),
                          formatLocalDisplay(jsonStr(review, "createdAt"))});
    m_impl->reviews.push_back(std::move(review));
  }
  m_impl->reviewTable->setRows(std::move(reviewRows));

  m_impl->jobs.clear();
  std::vector<std::vector<std::string>> jobRows;
  for (const Json &value : jsonArr(dashboard, "recentJobs")) {
    JsonObj job = jsonValObj(value);
    if (job.empty()) continue;
    const auto files = jsonInt64(job, "completedArtifacts") + jsonInt64(job, "failedArtifacts");
    jobRows.push_back({formatLocalDisplay(jsonStr(job, "createdAt")), jsonStr(job, "status"),
                       std::to_string(files)});
    m_impl->jobs.push_back(std::move(job));
  }
  m_impl->recentTable->setRows(std::move(jobRows));
  m_impl->host->requestRepaint();
}

} // namespace CyberSnapper::Gui
