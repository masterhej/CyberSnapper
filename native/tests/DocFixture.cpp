#include "core/Models.h"
#include "core/PlatformUtil.h"
#include "core/ProjectStore.h"
#include "core/SqliteDb.h"

#include <nuski/gfx/image.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

using namespace CyberSnapper;

namespace {

constexpr const char *ShowcaseUrl = "https://cyberbrand.net/";

std::filesystem::path utf8Path(std::string_view text) {
#ifdef _WIN32
  if (text.empty()) return {};
  const auto *first = reinterpret_cast<const char8_t *>(text.data());
  return std::filesystem::path(std::u8string_view(first, text.size()));
#else
  return std::filesystem::path(text);
#endif
}

std::filesystem::path sourceCapture(const std::string &name) {
  return std::filesystem::path(CYBERSNAPPER_SOURCE_ROOT) / "docs" / "fixtures" / name;
}

std::optional<std::vector<std::uint8_t>> readBytes(const std::filesystem::path &path) {
  std::ifstream input(path, std::ios::binary);
  if (!input) return std::nullopt;
  return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
}

bool writeBytes(const std::filesystem::path &path, const std::vector<std::uint8_t> &bytes) {
  std::error_code error;
  std::filesystem::create_directories(path.parent_path(), error);
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
  return output.good();
}

std::optional<nuski::gfx::Image> loadPng(const std::filesystem::path &path) {
  const std::optional<std::vector<std::uint8_t>> bytes = readBytes(path);
  if (!bytes) return std::nullopt;
  return nuski::gfx::decodePng(std::span<const std::uint8_t>(bytes->data(), bytes->size()));
}

bool savePng(const nuski::gfx::Image &image, const std::filesystem::path &path) {
  const std::vector<std::uint8_t> encoded = nuski::gfx::encodePng(image);
  return !encoded.empty() && writeBytes(path, encoded);
}

bool copySourceCapture(const std::string &name, const std::filesystem::path &path) {
  const std::optional<nuski::gfx::Image> image = loadPng(sourceCapture(name));
  return image && savePng(*image, path);
}

struct DiffResult {
  bool ok = false;
  std::int64_t mismatchedPixels = 0;
  std::int64_t analyzedPixels = 0;
  int width = 0;
  int height = 0;
};

std::string lowercaseAscii(std::string text);

struct JobTimeline {
  std::string createdAt;
  std::string startedAt;
  std::string finishedAt;
};

DiffResult drawDiff(const std::filesystem::path &baselinePath, const std::filesystem::path &currentPath,
                    const std::filesystem::path &path, double pixelThreshold) {
  const std::optional<nuski::gfx::Image> baseline = loadPng(baselinePath);
  const std::optional<nuski::gfx::Image> current = loadPng(currentPath);
  if (!baseline || !current || baseline->width != current->width || baseline->height != current->height ||
      baseline->width == 0 || baseline->height == 0)
    return {};

  const std::size_t width = baseline->width;
  const std::size_t height = baseline->height;
  if (width > std::numeric_limits<std::size_t>::max() / height / 4) return {};
  const std::size_t pixelBytes = width * height * 4;
  if (baseline->pixels.size() < pixelBytes || current->pixels.size() < pixelBytes) return {};

  nuski::gfx::Image image;
  image.width = baseline->width;
  image.height = baseline->height;
  image.pixels.resize(pixelBytes);
  DiffResult result{true, 0, static_cast<std::int64_t>(width * height),
                    static_cast<int>(image.width), static_cast<int>(image.height)};
  const double channelThreshold = pixelThreshold * 255.0;
  for (unsigned y = 0; y < image.height; ++y) {
    for (unsigned x = 0; x < image.width; ++x) {
      const std::size_t offset = (static_cast<std::size_t>(y) * image.width + x) * 4;
      int delta = 0;
      for (int channel = 0; channel < 4; ++channel) {
        delta = std::max(delta, std::abs(static_cast<int>(baseline->pixels[offset + channel]) -
                                         static_cast<int>(current->pixels[offset + channel])));
      }
      if (delta > channelThreshold) {
        ++result.mismatchedPixels;
        image.pixels[offset] = 255;
        image.pixels[offset + 1] = 0;
        image.pixels[offset + 2] = 96;
      } else {
        const int gray = (static_cast<int>(current->pixels[offset]) +
                          static_cast<int>(current->pixels[offset + 1]) +
                          static_cast<int>(current->pixels[offset + 2])) / 6 + 96;
        image.pixels[offset] = static_cast<std::uint8_t>(gray);
        image.pixels[offset + 1] = static_cast<std::uint8_t>(gray);
        image.pixels[offset + 2] = static_cast<std::uint8_t>(gray);
      }
      image.pixels[offset + 3] = 255;
    }
  }
  result.ok = savePng(image, path);
  return result;
}

JsonObj artifact(const std::string &id, const std::string &relativePath, const std::string &viewport,
                 const std::string &createdAt, const std::string &engine = "chromium",
                 const std::string &status = "succeeded") {
  const int width = viewport == "Mobile" ? 390 : viewport == "Tablet" ? 768 : 1440;
  const int height = viewport == "Mobile" ? 844 : viewport == "Tablet" ? 1024 : 900;
  return {{"id", id}, {"url", ShowcaseUrl}, {"engine", engine}, {"viewportId", lowercaseAscii(viewport)},
          {"targetId", "home"}, {"targetName", "Homepage"}, {"targetSetId", "target-set-production"},
          {"targetSetName", "Production site"},
          {"viewportName", viewport}, {"captureMode", "fullPage"}, {"format", "png"},
          {"relativePath", relativePath}, {"width", width}, {"height", height}, {"sha256", id + "-fixture"},
          {"status", status}, {"error", status == "failed" ? "Navigation timed out" : ""},
          {"createdAt", createdAt}};
}

std::string lowercaseAscii(std::string text) {
  for (char &letter : text) {
    if (letter >= 'A' && letter <= 'Z') letter = static_cast<char>(letter - 'A' + 'a');
  }
  return text;
}

bool bindAll(SqliteStmt &statement, const std::vector<std::string> &values) {
  for (std::size_t index = 0; index < values.size(); ++index) {
    if (!statement.bindText(static_cast<int>(index + 1), values[index])) return false;
  }
  return true;
}

bool setJobTimeline(const std::string &projectRoot, const std::string &jobId, const JobTimeline &timeline,
                    std::string *error) {
  SqliteDb database;
  std::string databaseError;
  bool updated = false;
  if (!database.open(utf8Path(projectRoot) / ".cybersnapper/project.sqlite", &databaseError)) {
    if (error) *error = databaseError;
    return false;
  }
  {
    SqliteStmt job = database.prepare(
        "UPDATE jobs SET created_at=?,started_at=?,finished_at=? WHERE id=?", &databaseError);
    updated = job && bindAll(job, {timeline.createdAt, timeline.startedAt, timeline.finishedAt, jobId}) &&
              job.exec(&databaseError) && database.changes() == 1;
    if (!updated && databaseError.empty()) databaseError = "Fixture job was not found";
  }
  if (updated) {
    SqliteStmt events = database.prepare(
        "UPDATE events SET created_at=?,event_json=json_set(event_json,'$.timestamp',?) WHERE job_id=?",
        &databaseError);
    updated = events && bindAll(events, {timeline.createdAt, timeline.createdAt, jobId}) &&
              events.exec(&databaseError);
  }
  database.close();
  if (!updated && error) *error = databaseError;
  return updated;
}

bool addJob(ProjectStore &store, const CaptureProfile &profile, const std::string &id,
            const std::string &source, const std::string &status, int completed, int failed,
            const std::vector<JsonObj> &artifacts, const JobTimeline &timeline,
            const std::string &message = {}) {
  JobRequest request;
  request.id = id;
  request.projectId = store.projectId();
  request.projectRoot = store.root();
  request.profileId = profile.id;
  request.source = source;
  request.urls = {ShowcaseUrl, "https://cyberbrand.net/pricing"};
  request.profile = profile;
  std::string error;
  if (!store.insertJob(request, &error) || !store.updateJob(id, "running")) return false;
  for (const JsonObj &value : artifacts) {
    if (!store.insertArtifact(id, value)) return false;
  }
  if (!store.updateJob(id, status, message, completed, failed)) return false;
  return setJobTimeline(store.root(), id, timeline, &error);
}

int fail(const std::string &message) {
  std::cerr << "cybersnapper-doc-fixture: " << message << '\n';
  return 1;
}

} // namespace

int main(int argc, char **argv) {
  if (argc != 2) return fail("provide the fixture project directory");
  const std::filesystem::path rootPath = std::filesystem::absolute(utf8Path(argv[1])).lexically_normal();
  const std::string root = Platform::toGenericUtf8(rootPath);

  ProjectStore store;
  std::string error;
  if (!store.create(root, "CYBER BRAND Portfolio", &error)) return fail(error);
  CaptureProfile profile = defaultProfile();
  profile.name = "Portfolio Capture";
  profile.viewports = {{"desktop", "Desktop", 1440, 900, 1.0, false, true},
                       {"tablet", "Tablet", 768, 1024, 1.0, true, true},
                       {"mobile", "Mobile", 390, 844, 2.0, true, true}};
  profile.engines = {"chromium", "firefox"};
  profile.formats = {"png", "webp"};
  profile.concurrency = 2;
  profile.contentBlocking.enabled = true;
  const JsonObj ruleset = store.saveContentRuleset(
      {{"name", "Portfolio banners"},
       {"rulesText",
        "! Hide consent banners on the portfolio sites\n"
        "example.org##.cookie-banner\n"
        "example.org##.consent-overlay\n"
        "||cdn.example.net/consent.js^$script\n"},
       {"actions", JsonArr{JsonObj{{"domains", JsonArr{"example.org"}},
           {"selector", "button#reject-all"}, {"action", "click"}, {"delayMs", 250}}}}},
      &error);
  if (!ruleset.empty()) {
    profile.contentBlocking.customRulesetIds.push_back(jsonStr(ruleset, "id"));
  } else {
    return fail(error);
  }
  profile.presentation.enabled = true;
  profile.presentation.scene = "aurora";
  profile.presentation.frame = "darkTablet";
  profile.presentation.aspect = "16:9";
  profile.presentation.padding = "balanced";
  profile.presentation.shadow = "soft";
  profile.comparisonEnabled = true;
  profile.comparisonIgnoreSelectors = {".timestamp", ".rotating-promo"};
  if (!store.saveProfile(profile, &error)) return fail(error);
  if (store.saveTargetSet({{"id", "target-set-production"}, {"name", "Portfolio projects"},
      {"description", "Websites and pages ready for portfolio capture"},
      {"targets", JsonArr{JsonObj{{"id", "home"}, {"label", "Homepage"}, {"url", ShowcaseUrl}, {"enabled", true}},
                               JsonObj{{"id", "pricing"}, {"label", "Pricing"}, {"url", "https://cyberbrand.net/pricing"}, {"enabled", true}},
                               JsonObj{{"id", "journal"}, {"label", "Insights"}, {"url", "https://cyberbrand.net/blog"}, {"enabled", false}}}}}, &error).empty()) return fail(error);
  if (store.saveTargetSet({{"id", "target-set-campaign"}, {"name", "Case study pages"},
      {"description", "Alternate pages used in detailed project stories"},
      {"targets", JsonArr{JsonObj{{"id", "detail"}, {"label", "The Forge"}, {"url", "https://cyberbrand.net/forge/"}, {"enabled", true}}}}}, &error).empty()) return fail(error);

  const std::string baseRelative = "captures/showcase/baseline.png";
  const std::string currentRelative = "captures/showcase/current.png";
  const std::string tabletRelative = "captures/showcase/tablet-dark.png";
  const std::string mobileRelative = "captures/showcase/mobile-dark.png";
  const std::string diffRelative = "captures/showcase/difference.png";
  const std::filesystem::path baselinePath = rootPath / baseRelative;
  const std::filesystem::path currentPath = rootPath / currentRelative;
  if (!copySourceCapture("cyberbrand-light-desktop.png", baselinePath) ||
      !copySourceCapture("cyberbrand-dark-desktop.png", currentPath) ||
      !copySourceCapture("cyberbrand-dark-tablet.png", rootPath / tabletRelative) ||
      !copySourceCapture("cyberbrand-dark-mobile.png", rootPath / mobileRelative)) {
    return fail("could not copy CYBER BRAND source captures");
  }
  const DiffResult diff = drawDiff(baselinePath, currentPath, rootPath / diffRelative, profile.pixelThreshold);
  if (!diff.ok) return fail("could not compare CYBER BRAND source captures");

  if (!addJob(store, profile, "job-api-failure", "api", "failed", 0, 1, {},
              {"2026-08-14T14:00:00.000Z", "2026-08-14T14:00:01.000Z", "2026-08-14T14:00:40.000Z"},
              "DNS lookup failed")) return fail("could not add API job");
  if (!addJob(store, profile, "job-weekday-schedule", "schedule:weekday", "succeeded", 12, 0,
              {artifact("artifact-schedule", tabletRelative, "Tablet", "2026-08-14T15:31:30.000Z", "firefox")},
              {"2026-08-14T15:30:00.000Z", "2026-08-14T15:30:01.000Z", "2026-08-14T15:32:00.000Z"})) return fail("could not add scheduled job");
  if (!addJob(store, profile, "job-partial", "gui", "partial", 5, 1,
              {artifact("artifact-partial", mobileRelative, "Mobile", "2026-08-14T16:16:00.000Z"),
               artifact("artifact-timeout", "captures/showcase/missing.png", "Desktop", "2026-08-14T16:16:30.000Z", "firefox", "failed")},
              {"2026-08-14T16:15:00.000Z", "2026-08-14T16:15:01.000Z", "2026-08-14T16:17:00.000Z"},
              "One Firefox target timed out")) return fail("could not add partial job");
  if (!addJob(store, profile, "job-baseline", "gui", "succeeded", 1, 0,
              {artifact("artifact-baseline", baseRelative, "Desktop", "2026-08-14T17:01:00.000Z")},
              {"2026-08-14T17:00:00.000Z", "2026-08-14T17:00:01.000Z", "2026-08-14T17:02:00.000Z"})) return fail("could not add baseline job");
  if (!addJob(store, profile, "job-visual-change", "schedule:release-watch", "succeeded", 1, 0,
              {artifact("artifact-current", currentRelative, "Desktop", "2026-08-14T18:01:00.000Z")},
              {"2026-08-14T18:00:00.000Z", "2026-08-14T18:00:01.000Z", "2026-08-14T18:02:00.000Z"})) return fail("could not add comparison job");

  const std::string key = std::string(ShowcaseUrl) + "|chromium|desktop|fullPage|png";
  if (!store.setBaseline(key, "artifact-baseline", baseRelative)) return fail("could not set baseline");
  if (!store.insertComparison({{"id", "comparison-release"}, {"jobId", "job-visual-change"},
                               {"comparisonKey", key}, {"baselineArtifactId", "artifact-baseline"},
                               {"currentArtifactId", "artifact-current"}, {"status", "changed"},
                               {"mismatchRatio", double(diff.mismatchedPixels) / double(diff.analyzedPixels)}, {"diffRelativePath", diffRelative},
                               {"url", ShowcaseUrl}, {"targetId", "home"}, {"targetName", "Homepage"},
                               {"targetSetId", "target-set-production"}, {"targetSetName", "Production site"},
                               {"engine", "chromium"}, {"viewportId", "desktop"}, {"viewportName", "Desktop"},
                               {"captureMode", "fullPage"}, {"format", "png"},
                               {"analysisWidth", diff.width}, {"analysisHeight", diff.height}, {"analysisScale", 1.0},
                               {"mismatchedPixels", diff.mismatchedPixels}, {"analyzedPixels", diff.analyzedPixels}, {"algorithmVersion", 2},
                               {"baselineRelativePath", baseRelative},
                               {"createdAt", "2026-08-14T18:02:10.000Z"}})) return fail("could not add comparison");
  if (!store.insertComparison({{"id", "comparison-mobile-baseline"}, {"jobId", "job-partial"},
                               {"comparisonKey", std::string(ShowcaseUrl) + "|chromium|mobile|fullPage|png"},
                               {"currentArtifactId", "artifact-partial"}, {"status", "missing_baseline"},
                               {"url", ShowcaseUrl}, {"targetId", "home"}, {"targetName", "Homepage"},
                               {"targetSetId", "target-set-production"}, {"targetSetName", "Production site"},
                               {"engine", "chromium"}, {"viewportId", "mobile"}, {"viewportName", "Mobile"},
                               {"captureMode", "fullPage"}, {"format", "png"}, {"analysisWidth", 390},
                               {"analysisHeight", 844}, {"analysisScale", 1.0},
                               {"createdAt", "2026-08-14T16:17:10.000Z"}})) return fail("could not add missing baseline");

  const JsonArr urls{ShowcaseUrl, "https://cyberbrand.net/pricing"};
  const std::vector<JsonObj> schedules{
      {{"id", "schedule-release"}, {"name", "Release candidate watch"}, {"enabled", true},
       {"profileId", "default"}, {"targetSetId", "target-set-production"}, {"urls", JsonArr{}},
       {"recurrence", JsonObj{{"type", "weekly"}, {"weekdays", JsonArr{1, 2, 3, 4, 5}},
                                   {"time", "08:30"}, {"timeZone", "America/Los_Angeles"}}},
       {"lastRun", "2026-08-14T15:30:00.000Z"}, {"nextRun", "2030-01-02T16:30:00.000Z"}, {"lastStatus", "succeeded"}},
      {{"id", "schedule-nightly"}, {"name", "Nightly visual archive"}, {"enabled", true},
       {"profileId", "default"}, {"urls", urls},
       {"recurrence", JsonObj{{"type", "daily"}, {"time", "02:00"}, {"timeZone", "UTC"}}},
       {"lastRun", "2026-08-14T02:00:00.000Z"}, {"nextRun", "2030-01-03T02:00:00.000Z"}, {"lastStatus", "succeeded"}},
      {{"id", "schedule-monthly"}, {"name", "Monthly compliance archive"}, {"enabled", false},
       {"profileId", "default"}, {"urls", JsonArr{ShowcaseUrl}},
       {"recurrence", JsonObj{{"type", "monthly"}, {"day", 1}, {"time", "09:00"}, {"timeZone", "UTC"}}},
       {"lastRun", "2026-08-01T09:00:00.000Z"}, {"nextRun", "2030-02-01T09:00:00.000Z"}, {"lastStatus", "succeeded"}},
  };
  for (const JsonObj &schedule : schedules) if (!store.upsertSchedule(schedule, &error)) return fail(error);
  std::cout << root << '\n';
  return 0;
}
