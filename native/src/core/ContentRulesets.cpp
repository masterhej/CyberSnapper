#include "core/ContentRulesets.h"

#include "core/Paths.h"
#include "core/PlatformUtil.h"
#include "core/ProjectStore.h"

#include <nuski/core/crypto.h>

#include <algorithm>
#include <string_view>

namespace CyberSnapper {

namespace {

std::filesystem::path pathFromUtf8(std::string_view value) {
#ifdef _WIN32
  if (value.empty()) return {};
  const auto *first = reinterpret_cast<const char8_t *>(value.data());
  return std::filesystem::path(std::u8string_view(first, value.size()));
#else
  return std::filesystem::path(value);
#endif
}

const std::vector<SubscriptionInfo> &catalog() {
  static const std::vector<SubscriptionInfo> subscriptions{
      {"easylist-cookie", "EasyList Cookie",
       "https://easylist-downloads.adblockplus.org/easylist_cookie.txt", "CC BY-SA 3.0", true},
      {"ublock-cookie", "uBlock Cookie Notices",
       "https://ublockorigin.github.io/uAssets/filters/annoyances-cookies.txt", "GPLv3", true},
      {"easylist-ads", "EasyList", "https://easylist.to/easylist/easylist.txt", "CC BY-SA 3.0", false},
      {"easyprivacy", "EasyPrivacy", "https://easylist.to/easylist/easyprivacy.txt", "CC BY-SA 3.0", false},
      {"ublock-annoyances", "uBlock Annoyances",
       "https://ublockorigin.github.io/uAssets/filters/annoyances.txt", "GPLv3", false},
  };
  return subscriptions;
}

struct Utf8Sequence {
  std::size_t bytes = 1;
  bool valid = false;
};

Utf8Sequence utf8Sequence(std::string_view text, std::size_t pos) {
  const auto lead = static_cast<unsigned char>(text[pos]);
  if (lead < 0x80) return {1, true};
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
  return {size, true};
}

std::string sanitizeUtf8(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (std::size_t pos = 0; pos < text.size();) {
    const Utf8Sequence sequence = utf8Sequence(text, pos);
    if (sequence.valid) out.append(text.substr(pos, sequence.bytes));
    else out += "\xef\xbf\xbd";
    pos += sequence.bytes;
  }
  return out;
}

std::string sha256Hex(std::string_view bytes) { return nuski::core::sha256(bytes); }

std::vector<std::string> splitRuleLines(std::string_view text) {
  std::vector<std::string> lines;
  for (std::string &line : Platform::splitLines(text)) {
    const std::string trimmed = Platform::trim(line);
    if (!trimmed.empty()) lines.push_back(trimmed);
  }
  return lines;
}

struct CollectedRules {
  std::vector<std::string> lines;
  JsonArr actions;
  JsonObj sources;
  std::vector<std::string> warnings;
};

CollectedRules collectSubscriptionRules(const std::vector<std::string> &subscriptionIds) {
  CollectedRules collected;
  for (const std::string &id : subscriptionIds) {
    const SubscriptionInfo *info = nullptr;
    for (const SubscriptionInfo &candidate : catalog()) {
      if (candidate.id == id) info = &candidate;
    }
    if (!info) {
      collected.warnings.push_back("Unknown subscription '" + id + "' was skipped");
      continue;
    }
    const std::optional<std::string> bytes =
        Platform::readFileBytes(pathFromUtf8(ContentRulesets::cachedListPath(id)));
    if (!bytes) {
      collected.warnings.push_back("Subscription '" + info->name +
                                   "' has not been downloaded yet; its rules are not included in this capture");
      continue;
    }
    if (bytes->size() > 10 * 1024 * 1024) {
      collected.warnings.push_back("Cached list for '" + info->name +
                                   "' exceeded the 10 MiB limit and was skipped");
      continue;
    }
    const std::vector<std::string> lines = splitRuleLines(sanitizeUtf8(*bytes));
    collected.lines.insert(collected.lines.end(), lines.begin(), lines.end());
    collected.sources[id] = JsonObj{{"name", info->name},
                                    {"digest", sha256Hex(*bytes)},
                                    {"license", info->license},
                                    {"sourceUrl", info->sourceUrl}};
  }
  return collected;
}

bool validSubscriptionId(const std::string &id) {
  return !id.empty() && std::all_of(id.begin(), id.end(), [](char c) {
    return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
  });
}

} // namespace

const std::vector<SubscriptionInfo> &subscriptionCatalog() { return catalog(); }

namespace ContentRulesets {

std::string cacheDirectory() {
  return Platform::toGenericUtf8(pathFromUtf8(Paths::cacheDir()) / "rulesets");
}

std::string cachedListPath(const std::string &subscriptionId) {
  // Subscription ids are fixed catalog identifiers; reject anything unexpected
  // rather than trusting a path component.
  if (!validSubscriptionId(subscriptionId)) return {};
  return Platform::toGenericUtf8(pathFromUtf8(cacheDirectory()) / (subscriptionId + ".txt"));
}

RulesetReferenceInfo buildSnapshot(ProjectStore *store, const CaptureProfile &profile, std::string *error) {
  RulesetReferenceInfo reference;
  if (error) error->clear();
  if (!profile.contentBlocking.enabled) return reference;

  CollectedRules collected = collectSubscriptionRules(profile.contentBlocking.subscriptionIds);

  // Custom rulesets live in the project database and travel with the project.
  for (const std::string &id : profile.contentBlocking.customRulesetIds) {
    const JsonObj ruleset = store ? store->contentRuleset(id) : JsonObj{};
    if (ruleset.empty()) {
      collected.warnings.push_back("Custom ruleset '" + id + "' was not found and was skipped");
      continue;
    }
    const std::string name = jsonStr(ruleset, "name");
    const std::string rulesText = jsonStr(ruleset, "rulesText");
    const std::vector<std::string> lines = splitRuleLines(rulesText);
    collected.lines.insert(collected.lines.end(), lines.begin(), lines.end());
    const JsonArr actions = jsonArr(ruleset, "actions");
    for (const Json &action : actions) {
      if (const auto *object = action.getIf<JsonObj>()) collected.actions.emplace_back(*object);
    }
    if (collected.actions.size() < actions.size()) {
      collected.warnings.push_back("Custom ruleset '" + name +
                                   "' contained malformed actions that were skipped");
    }
    collected.sources[id] = JsonObj{{"name", name},
                                    {"kind", jsonStr(ruleset, "kind")},
                                    {"digest", sha256Hex(rulesText)}};
  }

  std::size_t totalBytes = 0;
  for (const std::string &line : collected.lines) totalBytes += line.size() + 1;
  if (totalBytes > 32 * 1024 * 1024) {
    collected.warnings.push_back(
        "Combined filter text exceeded the 32 MiB limit; content blocking is limited to built-in consent "
        "handling for this capture");
    collected.lines.clear();
    collected.actions.clear();
    collected.sources.clear();
  }

  JsonObj payloadObject;
  payloadObject["subscriptions"] = collected.sources;
  JsonArr rulesJson;
  rulesJson.reserve(collected.lines.size());
  for (const std::string &line : collected.lines) rulesJson.emplace_back(line);
  payloadObject["rulesText"] = rulesJson;
  payloadObject["actions"] = collected.actions;
  std::string payload = jsonCompact(payloadObject);
  if (payload.size() > 32 * 1024 * 1024) {
    collected.warnings.push_back(
        "Encoded filter snapshot exceeded the 32 MiB limit; content blocking is limited to built-in consent "
        "handling for this capture");
    collected.lines.clear();
    collected.actions.clear();
    collected.sources.clear();
    payloadObject["subscriptions"] = collected.sources;
    payloadObject["rulesText"] = JsonArr{};
    payloadObject["actions"] = collected.actions;
    payload = jsonCompact(payloadObject);
  }

  const std::string digest = sha256Hex(payload);
  const std::string relativePath = ".cybersnapper/rulesets/" + digest + ".json";
  const std::string projectRoot = store ? store->root() : std::string{};
  if (projectRoot.empty()) {
    if (error) *error = "A writable project is required";
    return reference;
  }
  const std::filesystem::path destination = pathFromUtf8(projectRoot) / relativePath;
  const JsonObj envelope{{"format", 1}, {"digest", digest}, {"createdAt", utcNow()}, {"payload", payload}};
  if (!Platform::writeFileAtomic(destination, jsonCompact(envelope), error)) return reference;

  reference.enabled = true;
  reference.digest = digest;
  reference.relativePath = relativePath;
  reference.sources = collected.sources;
  reference.warnings = collected.warnings;
  return reference;
}

} // namespace ContentRulesets

} // namespace CyberSnapper
