#include "core/Models.h"

#include "core/PlatformUtil.h"
#include "core/TimeUtil.h"

#include <nuski/core/crypto.h>

#include <algorithm>
#include <chrono>
#include <unordered_set>

namespace CyberSnapper {

namespace {

struct DecodedCodePoint {
  std::size_t bytes = 1;
  std::uint32_t codePoint = 0xfffd;
  bool valid = false;
};

DecodedCodePoint decodeUtf8At(std::string_view text, std::size_t pos) {
  const auto lead = static_cast<unsigned char>(text[pos]);
  if (lead < 0x80) return {1, lead, true};
  std::size_t size = 0;
  std::uint32_t value = 0;
  std::uint32_t minimum = 0;
  if (lead >= 0xc2 && lead <= 0xdf) {
    size = 2;
    value = lead & 0x1f;
    minimum = 0x80;
  } else if (lead >= 0xe0 && lead <= 0xef) {
    size = 3;
    value = lead & 0x0f;
    minimum = 0x800;
  } else if (lead >= 0xf0 && lead <= 0xf4) {
    size = 4;
    value = lead & 0x07;
    minimum = 0x10000;
  } else {
    return {};
  }
  if (pos + size > text.size()) return {};
  for (std::size_t i = 1; i < size; ++i) {
    const auto continuation = static_cast<unsigned char>(text[pos + i]);
    if ((continuation & 0xc0) != 0x80) return {};
    value = (value << 6) | (continuation & 0x3f);
  }
  if (value < minimum || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) return {};
  return {size, value, true};
}

bool unicodeSpace(std::uint32_t cp) {
  return (cp >= 0x09 && cp <= 0x0d) || cp == 0x20 || cp == 0x85 || cp == 0xa0 || cp == 0x1680 ||
         (cp >= 0x2000 && cp <= 0x200a) || cp == 0x2028 || cp == 0x2029 || cp == 0x202f ||
         cp == 0x205f || cp == 0x3000;
}

std::string trimmed(std::string_view text) {
  std::size_t begin = 0;
  std::size_t end = text.size();
  while (begin < end) {
    const DecodedCodePoint decoded = decodeUtf8At(text, begin);
    if (!decoded.valid || !unicodeSpace(decoded.codePoint)) break;
    begin += decoded.bytes;
  }
  while (end > begin) {
    std::size_t start = end - 1;
    while (start > begin && (static_cast<unsigned char>(text[start]) & 0xc0) == 0x80) --start;
    const DecodedCodePoint decoded = decodeUtf8At(text, start);
    if (!decoded.valid || start + decoded.bytes != end || !unicodeSpace(decoded.codePoint)) break;
    end = start;
  }
  return std::string(text.substr(begin, end - begin));
}

std::string leftUtf16(std::string_view text, std::size_t units) {
  return Platform::truncateUtf16Units(text, units);
}

std::vector<std::string> stringList(const Json &value) {
  std::vector<std::string> out;
  const auto *array = value.getIf<JsonArr>();
  if (!array) return out;
  for (const Json &entry : *array) {
    const auto *text = entry.getIf<std::string>();
    if (!text) continue;
    const std::string normalized = trimmed(*text);
    if (!normalized.empty()) {
      out.push_back(leftUtf16(normalized, 4096));
      if (out.size() >= 1000) break;
    }
  }
  return out;
}

JsonArr jsonList(const std::vector<std::string> &values) { return stringListToJson(values); }

void removeDuplicates(std::vector<std::string> &values) {
  std::unordered_set<std::string> seen;
  std::vector<std::string> unique;
  unique.reserve(values.size());
  for (std::string &value : values) {
    if (seen.insert(value).second) unique.push_back(std::move(value));
  }
  values = std::move(unique);
}

void truncateList(std::vector<std::string> &values, std::size_t maximum) {
  if (values.size() > maximum) values.resize(maximum);
}

int boundedInt(const JsonObj &object, std::string_view key, int fallback, int low, int high) {
  return std::clamp(jsonInt(object, key, fallback), low, high);
}

double boundedDouble(const JsonObj &object, std::string_view key, double fallback, double low, double high) {
  return std::clamp(jsonDouble(object, key, fallback), low, high);
}

bool containsValue(const std::vector<std::string> &values, const std::string &needle) {
  return std::find(values.begin(), values.end(), needle) != values.end();
}

bool validHexColor(const std::string &color) {
  if (color.size() != 7 || color[0] != '#') return false;
  return std::all_of(color.begin() + 1, color.end(), [](char c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F');
  });
}

PresentationSettings presentationFromJson(const Json &value) {
  PresentationSettings settings;
  const auto *object = value.getIf<JsonObj>();
  if (!object) return settings;
  settings.enabled = jsonBool(*object, "enabled", false);
  settings.scene = jsonStr(*object, "scene", settings.scene);
  if (!containsValue({"clean", "aurora", "sunset", "midnight", "graphite", "customSolid"}, settings.scene)) {
    settings.scene = "aurora";
  }
  settings.frame = jsonStr(*object, "frame", settings.frame);
  if (!containsValue({"auto", "none", "roundedCard", "lightBrowser", "darkBrowser", "lightTablet",
                      "darkTablet", "lightPhone", "darkPhone"},
                     settings.frame)) {
    settings.frame = "auto";
  }
  settings.aspect = jsonStr(*object, "aspect", settings.aspect);
  if (!containsValue({"auto", "16:9", "4:3", "square"}, settings.aspect)) settings.aspect = "auto";
  settings.padding = jsonStr(*object, "padding", settings.padding);
  if (!containsValue({"compact", "balanced", "generous"}, settings.padding)) settings.padding = "balanced";
  settings.shadow = jsonStr(*object, "shadow", settings.shadow);
  if (!containsValue({"none", "soft", "strong"}, settings.shadow)) settings.shadow = "soft";
  const std::string color = Platform::toUpperAscii(trimmed(jsonStr(*object, "solidColor", settings.solidColor)));
  settings.solidColor = validHexColor(color) ? color : "#0B1220";
  return settings;
}

JsonObj presentationToJson(const PresentationSettings &settings) {
  return {{"enabled", settings.enabled}, {"scene", settings.scene}, {"frame", settings.frame},
          {"aspect", settings.aspect}, {"padding", settings.padding}, {"shadow", settings.shadow},
          {"solidColor", settings.solidColor}};
}

const std::vector<std::string> &knownSubscriptionIds() {
  static const std::vector<std::string> ids{"easylist-cookie", "ublock-cookie", "easylist-ads",
                                            "easyprivacy", "ublock-annoyances"};
  return ids;
}

// Profiles written before CyberSnapper 2.3 have no contentBlocking object. The
// old "Block common overlays" switch maps onto built-in banner handling: a
// profile that opted in keeps consent removal on, one that opted out stays off.
ContentBlockingSettings contentBlockingFromJson(const JsonObj &profile) {
  ContentBlockingSettings settings;
  const Json *value = jsonFind(profile, "contentBlocking");
  if (value && value->type() == Json::Type::Object) {
    const JsonObj object = jsonValObj(*value);
    settings.enabled = jsonBool(object, "enabled", false);
    settings.consentStrategy = jsonStr(object, "consentStrategy", settings.consentStrategy);
    if (settings.consentStrategy != "rejectThenDismiss" && settings.consentStrategy != "dismiss") {
      settings.consentStrategy = "rejectThenDismiss";
    }
    if (jsonHas(object, "subscriptionIds")) {
      std::vector<std::string> requested;
      if (const Json *subscriptions = jsonFind(object, "subscriptionIds")) requested = stringList(*subscriptions);
      removeDuplicates(requested);
      std::vector<std::string> accepted;
      for (const std::string &id : requested) {
        if (containsValue(knownSubscriptionIds(), id)) accepted.push_back(id);
      }
      settings.subscriptionIds = std::move(accepted);
    }
    if (const Json *custom = jsonFind(object, "customRulesetIds")) settings.customRulesetIds = stringList(*custom);
    truncateList(settings.customRulesetIds, 64);
    if (const Json *disabled = jsonFind(object, "disabledDomains")) settings.disabledDomains = stringList(*disabled);
    truncateList(settings.disabledDomains, 1000);
    // Snapshot pinning was exposed prematurely in 2.3.0 without storing a
    // profile-specific digest. Keep the JSON field stable but use the only
    // implemented, reproducible policy: snapshot the latest cached lists when
    // the job is submitted, then reuse that exact snapshot for retries.
    settings.versionPolicy = "latest";
    return settings;
  }
  settings.enabled = jsonBool(profile, "blockPopups", false);
  return settings;
}

JsonObj contentBlockingToJson(const ContentBlockingSettings &settings) {
  return {{"enabled", settings.enabled},
          {"consentStrategy", settings.consentStrategy},
          {"subscriptionIds", jsonList(settings.subscriptionIds)},
          {"customRulesetIds", jsonList(settings.customRulesetIds)},
          {"disabledDomains", jsonList(settings.disabledDomains)},
          {"versionPolicy", settings.versionPolicy}};
}

const Json *nullJson() {
  static const Json value;
  return &value;
}

} // namespace

CaptureProfile defaultProfile() {
  CaptureProfile profile;
  profile.id = "default";
  profile.name = "Default";
  profile.viewports = {
      {"desktop", "Desktop", 1920, 1080, 1.0, false, true},
      {"tablet", "Tablet", 768, 1024, 1.0, true, true},
      {"mobile", "Mobile", 375, 812, 1.0, true, true},
  };
  return profile;
}

JsonObj toJson(const Viewport &viewport) {
  return {{"id", viewport.id},
          {"name", viewport.name},
          {"width", viewport.width},
          {"height", viewport.height},
          {"deviceScaleFactor", viewport.deviceScaleFactor},
          {"mobile", viewport.mobile},
          {"enabled", viewport.enabled}};
}

Viewport viewportFromJson(const JsonObj &object) {
  Viewport viewport;
  viewport.id = jsonStr(object, "id", newId());
  viewport.name = leftUtf16(trimmed(jsonStr(object, "name", "Viewport")), 64);
  viewport.width = boundedInt(object, "width", 1920, 64, 16384);
  viewport.height = boundedInt(object, "height", 1080, 64, 16384);
  viewport.deviceScaleFactor = boundedDouble(object, "deviceScaleFactor", 1.0, 0.5, 4.0);
  viewport.mobile = jsonBool(object, "mobile", false);
  viewport.enabled = jsonBool(object, "enabled", true);
  return viewport;
}

JsonObj toJson(const CaptureProfile &profile) {
  JsonArr viewports;
  for (const Viewport &viewport : profile.viewports) viewports.emplace_back(toJson(viewport));
  return {{"id", profile.id},
          {"name", profile.name},
          {"viewports", viewports},
          {"engines", jsonList(profile.engines)},
          {"formats", jsonList(profile.formats)},
          {"captureMode", profile.captureMode},
          {"colorScheme", profile.colorScheme},
          {"elementSelector", profile.elementSelector},
          {"initialDelay", profile.initialDelay},
          {"scrollDelay", profile.scrollDelay},
          {"finalDelay", profile.finalDelay},
          {"concurrency", profile.concurrency},
          {"navigationTimeoutSeconds", profile.navigationTimeoutSeconds},
          {"selectorTimeoutSeconds", profile.selectorTimeoutSeconds},
          {"maxScrollSeconds", profile.maxScrollSeconds},
          {"maxPageHeight", profile.maxPageHeight},
          {"stripWhitespace", profile.stripWhitespace},
          {"blocklist", jsonList(profile.blocklist)},
          {"hideSelectors", jsonList(profile.hideSelectors)},
          {"waitForSelector", profile.waitForSelector},
          {"namingTemplate", profile.namingTemplate},
          {"collisionPolicy", profile.collisionPolicy},
          {"webpQuality", profile.webpQuality},
          {"avifQuality", profile.avifQuality},
          {"pdfFormat", profile.pdfFormat},
          {"pdfLandscape", profile.pdfLandscape},
          {"pdfMargin", profile.pdfMargin},
          {"comparisonEnabled", profile.comparisonEnabled},
          {"pixelThreshold", profile.pixelThreshold},
          {"mismatchThreshold", profile.mismatchThreshold},
          {"comparisonIgnoreSelectors", jsonList(profile.comparisonIgnoreSelectors)},
          {"presentation", presentationToJson(profile.presentation)},
          {"contentBlocking", contentBlockingToJson(profile.contentBlocking)}};
}

CaptureProfile profileFromJson(const JsonObj &object) {
  CaptureProfile profile = defaultProfile();
  profile.id = leftUtf16(trimmed(jsonStr(object, "id", profile.id)), 128);
  profile.name = leftUtf16(trimmed(jsonStr(object, "name", profile.name)), 128);
  const JsonArr viewportValues = jsonArr(object, "viewports");
  if (!viewportValues.empty()) {
    profile.viewports.clear();
    for (const Json &value : viewportValues) {
      if (const auto *viewport = value.getIf<JsonObj>()) profile.viewports.push_back(viewportFromJson(*viewport));
      if (profile.viewports.size() >= 100) break;
    }
  }
  std::vector<std::string> engines;
  if (const Json *value = jsonFind(object, "engines")) engines = stringList(*value);
  if (!engines.empty()) {
    removeDuplicates(engines);
    profile.engines = std::move(engines);
  }
  std::vector<std::string> formats;
  if (const Json *value = jsonFind(object, "formats")) formats = stringList(*value);
  if (!formats.empty()) {
    removeDuplicates(formats);
    profile.formats = std::move(formats);
  }
  profile.captureMode = jsonStr(object, "captureMode", profile.captureMode);
  profile.colorScheme = jsonStr(object, "colorScheme", "light");
  if (!containsValue({"light", "dark", "both"}, profile.colorScheme)) profile.colorScheme = "light";
  if (!containsValue({"fullPage", "viewport", "element"}, profile.captureMode)) profile.captureMode = "fullPage";
  profile.elementSelector = leftUtf16(trimmed(jsonStr(object, "elementSelector")), 4096);
  profile.initialDelay = boundedDouble(object, "initialDelay", profile.initialDelay, 0.0, 300.0);
  profile.scrollDelay = boundedDouble(object, "scrollDelay", profile.scrollDelay, 0.0, 300.0);
  profile.finalDelay = boundedDouble(object, "finalDelay", profile.finalDelay, 0.0, 300.0);
  profile.concurrency = boundedInt(object, "concurrency", profile.concurrency, 1, 10);
  profile.navigationTimeoutSeconds = boundedInt(object, "navigationTimeoutSeconds", 60, 1, 600);
  profile.selectorTimeoutSeconds = boundedInt(object, "selectorTimeoutSeconds", 30, 1, 300);
  profile.maxScrollSeconds = boundedInt(object, "maxScrollSeconds", 120, 5, 1800);
  profile.maxPageHeight = boundedInt(object, "maxPageHeight", 100000, 1000, 1000000);
  profile.stripWhitespace = jsonBool(object, "stripWhitespace", profile.stripWhitespace);
  if (const Json *value = jsonFind(object, "blocklist")) profile.blocklist = stringList(*value);
  if (const Json *value = jsonFind(object, "hideSelectors")) profile.hideSelectors = stringList(*value);
  profile.waitForSelector = leftUtf16(trimmed(jsonStr(object, "waitForSelector")), 4096);
  profile.namingTemplate = leftUtf16(trimmed(jsonStr(object, "namingTemplate", profile.namingTemplate)), 512);
  if (profile.namingTemplate.empty() || profile.namingTemplate == "{hostname}-{preset}") {
    profile.namingTemplate = "{url}-{preset}";
  }
  profile.collisionPolicy = jsonStr(object, "collisionPolicy", profile.collisionPolicy);
  if (!containsValue({"version", "overwrite", "skip"}, profile.collisionPolicy)) profile.collisionPolicy = "version";
  profile.webpQuality = boundedInt(object, "webpQuality", 80, 1, 100);
  profile.avifQuality = boundedInt(object, "avifQuality", 50, 1, 100);
  profile.pdfFormat = jsonStr(object, "pdfFormat", "A4");
  profile.pdfLandscape = jsonBool(object, "pdfLandscape", false);
  profile.pdfMargin = jsonStr(object, "pdfMargin", "0");
  profile.comparisonEnabled = jsonBool(object, "comparisonEnabled", false);
  profile.pixelThreshold = boundedDouble(object, "pixelThreshold", 0.10, 0.0, 1.0);
  profile.mismatchThreshold = boundedDouble(object, "mismatchThreshold", 0.001, 0.0, 1.0);
  if (const Json *value = jsonFind(object, "comparisonIgnoreSelectors")) {
    profile.comparisonIgnoreSelectors = stringList(*value);
  }
  profile.presentation = presentationFromJson(jsonFind(object, "presentation") ? *jsonFind(object, "presentation") : *nullJson());
  profile.contentBlocking = contentBlockingFromJson(object);
  return profile;
}

JsonObj toJson(const CaptureTarget &target) {
  return {{"id", target.id},
          {"name", target.name},
          {"url", target.url},
          {"targetSetId", target.targetSetId},
          {"targetSetName", target.targetSetName},
          {"enabled", target.enabled}};
}

CaptureTarget captureTargetFromJson(const JsonObj &object) {
  CaptureTarget target;
  target.id = leftUtf16(trimmed(jsonStr(object, "id", newId())), 128);
  target.name = leftUtf16(trimmed(jsonStr(object, "name")), 256);
  target.url = leftUtf16(trimmed(jsonStr(object, "url")), 4096);
  target.targetSetId = leftUtf16(trimmed(jsonStr(object, "targetSetId")), 128);
  target.targetSetName = leftUtf16(trimmed(jsonStr(object, "targetSetName")), 256);
  target.enabled = jsonBool(object, "enabled", true);
  return target;
}

JsonObj toJson(const JobRequest &request) {
  JsonArr targets;
  for (const CaptureTarget &target : request.targets) targets.emplace_back(toJson(target));
  JsonObj json{{"id", request.id},
               {"projectId", request.projectId},
               {"projectRoot", request.projectRoot},
               {"profileId", request.profileId},
               {"source", request.source},
               {"urls", jsonList(request.urls)},
               {"targetSetId", request.targetSetId},
               {"targets", targets},
               {"profile", toJson(request.profile)},
               {"baselines", request.baselines},
               {"allowLocalhost", request.allowLocalhost}};
  // The worker contract carries ruleset provenance as a nested object; omit it
  // entirely when no snapshot was produced.
  if (!request.rulesetDigest.empty()) {
    json["ruleset"] = JsonObj{{"digest", request.rulesetDigest},
                              {"relativePath", request.rulesetRelativePath},
                              {"sources", request.rulesetSources},
                              {"warnings", jsonList(request.rulesetWarnings)}};
  }
  return json;
}

JobRequest jobRequestFromJson(const JsonObj &object) {
  JobRequest request;
  request.id = jsonStr(object, "id", newId());
  request.projectId = jsonStr(object, "projectId");
  request.projectRoot = jsonStr(object, "projectRoot");
  request.profileId = jsonStr(object, "profileId", "default");
  request.source = jsonStr(object, "source", "gui");
  if (const Json *value = jsonFind(object, "urls")) request.urls = stringList(*value);
  request.targetSetId = leftUtf16(trimmed(jsonStr(object, "targetSetId")), 128);
  for (const Json &value : jsonArr(object, "targets")) {
    if (const auto *target = value.getIf<JsonObj>()) request.targets.push_back(captureTargetFromJson(*target));
    if (request.targets.size() >= 1000) break;
  }
  request.profile = profileFromJson(jsonObj(object, "profile"));
  request.baselines = jsonObj(object, "baselines");
  request.allowLocalhost = jsonBool(object, "allowLocalhost", false);
  const JsonObj ruleset = jsonObj(object, "ruleset");
  request.rulesetDigest = leftUtf16(trimmed(jsonStr(ruleset, "digest")), 128);
  request.rulesetRelativePath = leftUtf16(trimmed(jsonStr(ruleset, "relativePath")), 4096);
  request.rulesetSources = jsonObj(ruleset, "sources");
  if (const Json *value = jsonFind(ruleset, "warnings")) request.rulesetWarnings = stringList(*value);
  return request;
}

JsonObj toJson(const JobRecord &record) {
  return {{"id", record.id},
          {"projectId", record.projectId},
          {"status", record.status},
          {"source", record.source},
          {"createdAt", record.createdAt},
          {"startedAt", record.startedAt},
          {"finishedAt", record.finishedAt},
          {"error", record.error},
          {"completedArtifacts", record.completedArtifacts},
          {"failedArtifacts", record.failedArtifacts},
          {"request", record.request}};
}

std::string utcNow() { return formatIsoUtc(std::chrono::system_clock::now(), true); }

std::string newId() { return nuski::core::uuidV4(); }

std::string normalizedJobStatus(const std::string &status) {
  static const std::vector<std::string> allowed{"queued", "preparing", "running", "cancelling", "succeeded",
                                                "partial", "failed", "cancelled", "interrupted"};
  return containsValue(allowed, status) ? status : "failed";
}

} // namespace CyberSnapper
