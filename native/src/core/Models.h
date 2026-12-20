#pragma once

#include "core/JsonUtil.h"

#include <string>
#include <vector>

namespace CyberSnapper {

struct Viewport {
  std::string id;
  std::string name;
  int width = 1920;
  int height = 1080;
  double deviceScaleFactor = 1.0;
  bool mobile = false;
  bool enabled = true;
};

struct PresentationSettings {
  bool enabled = false;
  std::string scene{"aurora"};
  std::string frame{"auto"};
  std::string aspect{"auto"};
  std::string padding{"balanced"};
  std::string shadow{"soft"};
  std::string solidColor{"#0B1220"};
};

struct ContentBlockingSettings {
  bool enabled = true;
  std::string consentStrategy{"rejectThenDismiss"};
  std::vector<std::string> subscriptionIds{"easylist-cookie", "ublock-cookie"};
  std::vector<std::string> customRulesetIds;
  std::vector<std::string> disabledDomains;
  std::string versionPolicy{"latest"};
};

struct CaptureProfile {
  std::string id;
  std::string name;
  std::vector<Viewport> viewports;
  std::vector<std::string> engines{"chromium"};
  std::vector<std::string> formats{"png"};
  std::string captureMode{"fullPage"};
  std::string colorScheme{"light"};
  std::string elementSelector;
  double initialDelay = 1.5;
  double scrollDelay = 1.8;
  double finalDelay = 1.0;
  int concurrency = 1;
  int navigationTimeoutSeconds = 60;
  int selectorTimeoutSeconds = 30;
  int maxScrollSeconds = 120;
  int maxPageHeight = 100000;
  bool stripWhitespace = true;
  std::vector<std::string> blocklist;
  std::vector<std::string> hideSelectors;
  std::string waitForSelector;
  std::string namingTemplate{"{url}-{preset}"};
  std::string collisionPolicy{"version"};
  int webpQuality = 80;
  int avifQuality = 50;
  std::string pdfFormat{"A4"};
  bool pdfLandscape = false;
  std::string pdfMargin{"0"};
  bool comparisonEnabled = false;
  double pixelThreshold = 0.10;
  double mismatchThreshold = 0.001;
  std::vector<std::string> comparisonIgnoreSelectors;
  PresentationSettings presentation;
  ContentBlockingSettings contentBlocking;
};

struct CaptureTarget {
  std::string id;
  std::string name;
  std::string url;
  std::string targetSetId;
  std::string targetSetName;
  bool enabled = true;
};

struct JobRequest {
  std::string id;
  std::string projectId;
  std::string projectRoot;
  std::string profileId;
  std::string source{"gui"};
  std::vector<std::string> urls;
  std::string targetSetId;
  std::vector<CaptureTarget> targets;
  CaptureProfile profile;
  JsonObj baselines;
  bool allowLocalhost = false;
  std::string rulesetDigest;
  std::string rulesetRelativePath;
  JsonObj rulesetSources;
  std::vector<std::string> rulesetWarnings;
};

struct JobRecord {
  std::string id;
  std::string projectId;
  std::string status;
  std::string source;
  std::string createdAt;
  std::string startedAt;
  std::string finishedAt;
  std::string error;
  int completedArtifacts = 0;
  int failedArtifacts = 0;
  JsonObj request;
};

CaptureProfile defaultProfile();
JsonObj toJson(const Viewport &viewport);
Viewport viewportFromJson(const JsonObj &object);
JsonObj toJson(const CaptureProfile &profile);
CaptureProfile profileFromJson(const JsonObj &object);
JsonObj toJson(const CaptureTarget &target);
CaptureTarget captureTargetFromJson(const JsonObj &object);
JsonObj toJson(const JobRequest &request);
JobRequest jobRequestFromJson(const JsonObj &object);
JsonObj toJson(const JobRecord &record);

std::string utcNow();
std::string newId();
std::string normalizedJobStatus(const std::string &status);

} // namespace CyberSnapper
