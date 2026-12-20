#include "gui/AppState.h"

#include "core/PlatformUtil.h"

#include <nuski/core/url.h>

#include <algorithm>
#include <charconv>
#include <cctype>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#endif

namespace CyberSnapper::Gui {
namespace {
JsonObj findById(const JsonArr &items, std::string_view id) {
  for (const auto &item : items) {
    const auto *object = item.getIf<JsonObj>();
    if (object && jsonStr(*object, "id") == id) return *object;
  }
  return {};
}

bool validPort(const std::optional<std::string> &port) {
  if (!port) return true;
  unsigned number = 0;
  const auto end = port->data() + port->size();
  auto parsed = std::from_chars(port->data(), end, number);
  return parsed.ec == std::errc{} && parsed.ptr == end && number > 0 && number <= 65535;
}

// Browsers also accept compact IPv4 hosts such as 127.1 and integer literals.
bool isCompactLoopback(std::string_view host) {
  if (host.empty() || !std::isdigit(static_cast<unsigned char>(host.front()))) return false;
  std::uint32_t address = 0;
  for (int shift = 24; shift >= 0; shift -= 8) {
    const auto dot = host.find('.');
    auto part = host.substr(0, dot);
    const int base = part.starts_with("0x") ? 16 : part.starts_with('0') ? 8 : 10;
    if (base == 16) part.remove_prefix(2);
    std::uint32_t value = 0;
    const auto end = part.data() + part.size();
    const auto parsed = std::from_chars(part.data(), end, value, base);
    if (parsed.ec != std::errc{} || parsed.ptr != end) return false;
    if (dot == host.npos) {
      const auto limit = std::uint64_t{1} << (shift + 8);
      return value < limit && ((address | value) >> 24) == 127;
    }
    if (value > 255) return false;
    address |= value << shift;
    host.remove_prefix(dot + 1);
  }
  return false;
}

bool isLocalHost(const std::string &host) {
  if (host == "localhost" || host.ends_with(".localhost")) return true;
  // Only loopback is controlled by this preference. Other non-global addresses
  // are subject to the worker's separate network policy.
  if (host.starts_with('[') && host.ends_with(']')) {
    in6_addr address{};
    const auto literal = host.substr(1, host.size() - 2);
    if (inet_pton(AF_INET6, literal.c_str(), &address) != 1) return false;
    return IN6_IS_ADDR_LOOPBACK(&address) ||
           (IN6_IS_ADDR_V4MAPPED(&address) && address.s6_addr[12] == 127);
  }
  in_addr address{};
  if (inet_pton(AF_INET, host.c_str(), &address) == 1) return (ntohl(address.s_addr) >> 24) == 127;
  return isCompactLoopback(host);
}

std::string urlError(const std::string &url, bool allowLocalhost) {
  std::string encoded;
  for (unsigned char ch : url) {
    if (ch < 128) encoded += static_cast<char>(ch);
    else encoded += nuski::core::Url::percentEncode(std::string(1, static_cast<char>(ch)));
  }
  auto parsed = nuski::core::Url::parse(encoded);
  auto scheme = parsed ? Platform::toLowerAscii(parsed->scheme) : "";
  if (!parsed || !parsed->hasAuthority || (scheme != "http" && scheme != "https") || parsed->host.empty() ||
      !validPort(parsed->port)) return "Enter a valid HTTP or HTTPS URL.";
  if (parsed->userinfo) return "Remove embedded credentials from URLs.";
  auto host = Platform::toLowerAscii(nuski::core::Url::percentDecode(parsed->host).value_or(""));
  if (host.ends_with('.')) host.pop_back();
  if (host.empty() || host.starts_with('.') || host.ends_with('.') || host.find("..") != host.npos)
    return "Enter a valid hostname.";
  if (!parsed->host.starts_with('[')) {
    for (auto &label : Platform::split(host, '.')) {
      if (label.starts_with('-') || label.ends_with('-') ||
          std::ranges::any_of(label, [](unsigned char ch) {
            return ch < 128 && !std::isalnum(ch) && ch != '-' && ch != '_';
          })) return "Enter a valid hostname.";
    }
  }
  if (!allowLocalhost && isLocalHost(host))
    return "Enable localhost access in project settings to capture local sites.";
  return {};
}

std::vector<std::string> knownKeys(const std::vector<std::string> &input, bool appendMissing) {
  const auto defaults = AppState::defaultToolbarOrder();
  std::vector<std::string> result;
  auto append = [&](const std::string &key) {
    if (std::ranges::find(result, key) == result.end()) result.push_back(key);
  };
  for (const auto &key : input)
    if (std::ranges::find(defaults, key) != defaults.end()) append(key);
  if (appendMissing)
    for (const auto &key : defaults) append(key);
  return result;
}
} // namespace

std::string normalizeCaptureUrl(std::string_view raw) {
  auto url = Platform::trim(raw);
  if (url.empty()) return url;
  if (url.starts_with("//")) return "https:" + url;
  const auto colon = url.find(':');
  if (colon < url.find_first_of("/?#") && !url.starts_with('[')) {
    const auto port = std::string_view(url).substr(colon + 1);
    if (port.empty() || !std::isdigit(static_cast<unsigned char>(port.front()))) return url;
  }
  return "https://" + url;
}

bool isTerminalJobStatus(std::string_view status) {
  return status == "succeeded" || status == "partial" || status == "failed" ||
         status == "cancelled" || status == "interrupted";
}

bool isActiveBrowserState(std::string_view state) {
  return state == "queued" || state == "preparing" || state == "installing" ||
         state == "downloading" || state == "verifying" || state == "cancelling";
}

std::string humanizeToken(std::string_view token) {
  if (token == "webkit") return "WebKit";
  std::string text;
  for (unsigned char ch : token) {
    if (ch == '_' || ch == '-' || std::isspace(ch)) {
      if (!text.empty() && text.back() != ' ') text += ' ';
    } else {
      if (std::isupper(ch) && !text.empty() && std::islower(static_cast<unsigned char>(text.back())))
        text += ' ';
      text += static_cast<char>(text.empty() ? std::toupper(ch) : ch);
    }
  }
  return Platform::trim(text);
}

std::vector<std::string> parseCommaList(std::string_view text) {
  std::vector<std::string> result;
  for (const auto &part : Platform::split(text, ',')) {
    auto value = Platform::trim(part);
    if (!value.empty()) result.push_back(std::move(value));
  }
  return result;
}

std::string joinCommaList(const JsonArr &items) {
  return Platform::join(jsonToStringList(items), ", ");
}

AppState::AppState(std::filesystem::path settingsPath) : settings(std::move(settingsPath)) {}

bool AppState::browserOperationsPending() const {
  return std::ranges::any_of(browserStates, [](const auto &entry) {
    return isActiveBrowserState(jsonStr(entry.second, "state"));
  });
}

std::string AppState::activeProjectRoot() const { return jsonStr(findProject(projectId), "root"); }
JsonObj AppState::findProject(std::string_view id) const { return findById(projects, id); }
JsonObj AppState::findProfile(std::string_view id) const { return findById(profiles, id); }

bool AppState::applyCaptureEvent(const JsonObj &event) {
  const auto type = jsonStr(event, "type");
  if (type == "worker_log") return false;
  const auto project = jsonStr(event, "projectId");
  const auto id = jsonStr(event, "jobId");
  if (id.empty() || (!project.empty() && project != projectId)) return false;
  const auto sequence = jsonInt64(event, "sequence");
  auto it = captureEvents.find(id);
  if (sequence <= 0 || (it != captureEvents.end() && sequence <= jsonInt64(it->second, "sequence")))
    return false;

  auto &job = captureEvents[id];
  if (type == "job_started" || type == "job_queued") job.clear();
  job["jobId"] = id;
  job["sequence"] = sequence;
  job["type"] = type;
  for (auto key : {"completed", "failed", "totalArtifacts", "omittedArtifacts", "totalTargets"})
    if (auto value = jsonFind(event, key)) job[key] = *value;

  // Targets, artifacts and comparisons have their own statuses and messages.
  if (type.starts_with("job_")) {
    auto status = jsonStr(event, "status", jsonStr(job, "status", "running"));
    if (type == "job_started") status = "running";
    else if (type == "job_queued" || type == "job_preparing" || type == "job_cancelling" ||
             isTerminalJobStatus(type.substr(4))) status = type.substr(4);
    job["status"] = status;
    if (jsonHas(event, "message")) job["message"] = jsonStr(event, "message");
    else if (isTerminalJobStatus(status)) job.erase("message");
  }
  auto tasks = jsonObj(job, "tasks");
  const auto position = std::to_string(jsonInt(event, "position"));
  auto stage = jsonStr(event, "stage");
  if (stage.empty()) stage = jsonStr(event, "message");
  if (type == "target_progress") {
    job.erase("stage");
    if (stage.empty()) stage = "Capturing";
    tasks[position] = position + "/" + std::to_string(jsonInt(job, "totalTargets")) + " · " +
                      jsonStr(event, "url") + " · " + jsonStr(event, "viewportName") + " · " +
                      jsonStr(event, "engine") + " · " + jsonStr(event, "colorScheme") + " — " +
                      stage + " (" + std::to_string(jsonInt(event, "elapsedSeconds")) + " s)";
  } else if (type == "target_finished") {
    tasks.erase(position);
  } else if (type == "job_stage") {
    if (stage.empty()) job.erase("stage");
    else job["stage"] = stage;
  }
  if (isTerminalJobStatus(jsonStr(job, "status"))) {
    tasks.clear();
    job.erase("stage");
  }
  // JSON object keys are strings, so position 10 would otherwise precede 2.
  std::map<int, std::string> ordered;
  for (const auto &[key, value] : tasks) {
    int number = 0;
    std::from_chars(key.data(), key.data() + key.size(), number);
    ordered.emplace(number, jsonValStr(value));
  }
  job["tasks"] = std::move(tasks);
  std::string detail;
  for (const auto &[number, line] : ordered) {
    if (!detail.empty()) detail += '\n';
    detail += line;
  }
  if (detail.empty()) detail = jsonStr(job, "stage", jsonStr(job, "message"));
  job["detail"] = std::move(detail);
  latestCaptureJobId = id;
  captureEventUpdated.emit(id);
  return true;
}

void AppState::applyBrowserState(const std::string &engine, const JsonObj &update) {
  if (engine.empty()) return;
  auto &browser = browserStates[engine];
  const auto state = jsonStr(update, "state");
  if (jsonHas(update, "downloaded") || (jsonHas(update, "installId") &&
      jsonStr(update, "installId") != jsonStr(browser, "installId"))) browser.clear();
  for (const auto &[key, value] : update) browser[key] = value;
  browser["engine"] = engine;
  if (!state.empty() && !jsonHas(update, "ready")) browser["ready"] = state == "ready";
  if (jsonBool(browser, "ready") && !isActiveBrowserState(jsonStr(browser, "state")))
    installedBrowsers.insert(engine);
  else installedBrowsers.erase(engine);
  browsersChanged.emit(engine);
}

CapturePlanResult AppState::computeCapturePlan(const JsonObj &draft, bool targetSetMode,
                                              const std::string &targetSetId,
                                              const std::string &urlsText) const {
  CapturePlanResult plan;
  auto &errors = plan.errors;
  std::int64_t urls = 0;
  if (targetSetMode) {
    const auto set = findById(targetSets, targetSetId);
    urls = std::max(0, jsonInt(set, "enabledCount"));
    if (set.empty()) errors.emplace_back("Select a target set.");
    else if (!urls) errors.emplace_back("Enable at least one target in the selected set.");
  } else {
    for (const auto &line : Platform::splitLines(urlsText)) {
      const auto url = normalizeCaptureUrl(line);
      if (url.empty()) continue;
      ++urls;
      auto error = urlError(url, allowLocalhost);
      if (!error.empty() && std::ranges::find(errors, error) == errors.end()) errors.push_back(error);
    }
    if (!urls) errors.emplace_back("Enter at least one URL.");
  }
  if (urls > 1000) errors.emplace_back("A job may contain at most 1,000 URLs.");
  const auto mode = jsonStr(draft, "captureMode");
  std::int64_t viewports = 0;
  bool mobile = false;
  bool oversized = false;
  for (const auto &item : jsonArr(draft, "viewports")) {
    const auto *object = item.getIf<JsonObj>();
    if (!object) continue;
    auto viewport = viewportFromJson(*object);
    if (!viewport.enabled) continue;
    ++viewports;
    mobile |= viewport.mobile;
    if (mode == "viewport" && double(viewport.width) * viewport.height *
        viewport.deviceScaleFactor * viewport.deviceScaleFactor > 64000000)
      oversized = true;
  }
  if (oversized) errors.emplace_back("A viewport capture may contain at most 64 million device pixels.");
  const auto selections = [&draft](std::string_view key) {
    const auto items = jsonStrList(draft, key);
    return std::set<std::string>(items.begin(), items.end());
  };
  const auto engines = selections("engines");
  const auto formats = selections("formats");
  if (!viewports) errors.emplace_back("Enable at least one viewport.");
  if (engines.empty()) errors.emplace_back("Select at least one browser.");
  if (formats.empty()) errors.emplace_back("Select at least one output format.");
  if (mode == "element" && Platform::trim(jsonStr(draft, "elementSelector")).empty())
    errors.emplace_back("Element capture requires a CSS selector.");
  for (const auto &engine : engines) {
    if (engine != "chromium" && engine != "firefox" && engine != "webkit")
      errors.push_back("Unsupported browser " + engine);
    else if (!installedBrowsers.contains(engine))
      errors.push_back(humanizeToken(engine) + " is not ready. Install or verify it in Settings.");
  }
  for (const auto &format : formats)
    if (format != "png" && format != "webp" && format != "avif" && format != "pdf")
      errors.push_back("Unsupported output format " + format);
  const bool pdf = formats.contains("pdf");
  const bool chromium = engines.contains("chromium");
  if (pdf && !chromium) errors.emplace_back("PDF output requires Chromium.");
  const bool both = jsonStr(draft, "colorScheme") == "both";
  const auto targets = urls * viewports * (both ? 2 : 1);
  const auto images = targets * (std::ssize(formats) - pdf) * std::ssize(engines);
  plan.originals = images + (pdf && chromium ? targets : 0);
  if (jsonBool(jsonObj(draft, "presentation"), "enabled")) plan.portfolioCopies = images;
  plan.totalFiles = plan.originals + plan.portfolioCopies;
  if (plan.totalFiles > 10000) errors.emplace_back("A job may create at most 10,000 files.");
  plan.summary = std::to_string(urls) + " URLs × " + std::to_string(viewports) + " viewports × " +
                 std::to_string(engines.size()) + " browsers" + (both ? " × 2 (Light + Dark)" : "") +
                 " · " + std::to_string(plan.originals) + " originals";
  if (plan.portfolioCopies) plan.summary += " + " + std::to_string(plan.portfolioCopies) + " portfolio copies";
  plan.summary += " · " + std::to_string(plan.totalFiles) + " files";
  if (mobile && engines.contains("firefox"))
    plan.summary += " · Firefox uses mobile viewport dimensions without mobile emulation.";
  return plan;
}

std::vector<std::string> AppState::defaultToolbarOrder() {
  return {"dashboard", "capture", "review", "history", "targets", "schedules", "settings",
          "help", "newProject", "openProject", "refresh", "about", "quit"};
}

std::vector<std::string> AppState::defaultToolbarPinned() {
  return {"dashboard", "capture", "review", "history", "targets", "schedules", "settings"};
}

std::vector<std::string> AppState::toolbarOrder() const {
  return knownKeys(settings.getStringList("toolbar/order"), true);
}

std::vector<std::string> AppState::toolbarPinned() const {
  if (!settings.contains("toolbar/pinned")) return defaultToolbarPinned();
  return knownKeys(settings.getStringList("toolbar/pinned"), false);
}

void AppState::setToolbarPreferences(const std::vector<std::string> &order,
                                     const std::vector<std::string> &pinned) {
  settings.setStringList("toolbar/order", knownKeys(order, true));
  settings.setStringList("toolbar/pinned", knownKeys(pinned, false));
  settings.sync();
}

} // namespace CyberSnapper::Gui
