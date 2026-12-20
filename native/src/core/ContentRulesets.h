#pragma once

#include "core/JsonUtil.h"
#include "core/Models.h"

#include <string>
#include <vector>

namespace CyberSnapper {

class ProjectStore;

struct SubscriptionInfo {
  std::string id;
  std::string name;
  std::string sourceUrl;
  std::string license;
  bool defaultEnabled = false;
};

const std::vector<SubscriptionInfo> &subscriptionCatalog();

struct RulesetReferenceInfo {
  bool enabled = false;
  std::string digest;
  std::string relativePath;
  JsonObj sources;
  std::vector<std::string> warnings;
};

namespace ContentRulesets {

std::string cacheDirectory();
std::string cachedListPath(const std::string &subscriptionId);

RulesetReferenceInfo buildSnapshot(ProjectStore *store, const CaptureProfile &profile,
                                   std::string *error = nullptr);

} // namespace ContentRulesets

} // namespace CyberSnapper
