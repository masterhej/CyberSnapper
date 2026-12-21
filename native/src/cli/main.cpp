#include "core/Paths.h"
#include "core/PlatformUtil.h"
#include "core/Rpc.h"

#include <nuski/core/cli.h>
#include <nuski/core/process.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <thread>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#endif

using namespace CyberSnapper;
using namespace std::chrono_literals;

namespace {

std::atomic_flag interrupted;

void interruptHandler(int) { interrupted.test_and_set(); }

std::filesystem::path utf8Path(std::string_view text) {
  return std::u8string(text.begin(), text.end());
}

bool oneOf(std::string_view value, std::initializer_list<std::string_view> options) {
  return std::find(options.begin(), options.end(), value) != options.end();
}

void printJson(const JsonObj &value) { std::cout << jsonIndented(value, 4) << '\n'; }

void printHelp() {
  std::cout << R"(Usage: cybersnapper-cli [options] command [arguments...]
  capture [URLs...]        Queue a capture and wait for completion
  jobs [--limit count]     List recent jobs (default 50)
  job show|cancel|retry <job-id>
  projects [list|open <folder>|create <folder> [name]]
  targets [list|show <target-set-id>]
  review [list|accept|ignore|reset <comparison-id> [--revision number]]
  schedules [list|run <schedule-id>]
  browsers [status|install <engine> [--force] [--wait]|verify <engine>|cancel <install-id>]
  api [status|enable|disable|token]
  agent [status|stop [--force]]

Options:
  -h, --help               Display this help
  -v, --version            Display the CLI version
  -p, --project <id>       Select a project
  --json                   Print machine-readable JSON
  -f, --file <path>        Read capture URLs from a text file
  --profile <id>           Select a capture profile (default "default")
  --target-set <id>        Capture a saved target set
  --engine <engine>        Browser engine (repeatable)
  --format <format>        Output format (repeatable)
  --mode <mode>            fullPage, viewport, or element
  --selector <selector>    CSS selector for element capture
  --theme <theme>          light, dark, or both
  --timeout <seconds>      Navigation timeout (1 to 600)
  --no-wait                Return immediately after queuing a capture
  --wait                   Wait for a browser installation
  --force                  Force a browser repair or agent stop
)";
}

std::vector<std::string> commandArguments(int argc, char **argv) {
#ifdef _WIN32
  // The narrow Windows argv uses the system code page. RPC text is UTF-8.
  int count = 0;
  if (auto **wide = CommandLineToArgvW(GetCommandLineW(), &count)) {
    std::vector<std::string> args;
    for (int i = 1; i < count; ++i) {
      const int length = WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, nullptr, 0, nullptr, nullptr);
      std::string value(length, '\0');
      if (length) {
        WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, value.data(), length, nullptr, nullptr);
        value.pop_back();
      }
      args.push_back(std::move(value));
    }
    LocalFree(wide);
    return args;
  }
#endif
  return std::vector<std::string>(argv + 1, argv + argc);
}

nuski::CliResult parseOptions(const std::vector<std::string> &input, std::vector<std::string> &engines,
                              std::vector<std::string> &formats) {
  nuski::CliParser parser;
  for (const auto *name : {"json", "no-wait", "force", "wait"})
    parser.addFlag(name);
  constexpr std::string_view valueOptions[] = {"project", "file",   "profile", "target-set",
                                               "engine",  "format", "mode",    "selector",
                                               "limit",   "theme",  "timeout", "revision"};
  for (auto name : valueOptions)
    parser.addOption(std::string(name));

  // CliParser accepts long names and keeps the last value of each option.
  // Expand short names and retain all engine and format selections in order.
  std::vector<std::string> joined;
  joined.reserve(input.size()); // Keep views into short strings stable until parse().
  std::vector<std::string_view> args;
  for (std::size_t i = 0; i < input.size(); ++i) {
    std::string_view arg = input[i];
    if (arg == "--") {
      for (; i < input.size(); ++i)
        args.emplace_back(input[i]);
      break;
    }
    if (arg == "-h" || arg == "--help-all")
      arg = "--help";
    else if (arg == "-v")
      arg = "--version";
    else if (arg.starts_with("-p") || arg.starts_with("-f")) {
      const char *name = arg[1] == 'p' ? "--project" : "--file";
      if (arg.size() > 2) {
        auto &expanded = joined.emplace_back(name);
        expanded += '=';
        expanded += arg.substr(arg[2] == '=' ? 3 : 2);
        arg = expanded;
      } else {
        arg = name;
      }
    } else if (arg.size() > 1 && arg.front() == '-' && !arg.starts_with("--")) {
      nuski::CliResult invalid;
      invalid.error = "Unknown option: " + std::string(arg);
      return invalid;
    }
    args.push_back(arg);
    if (!arg.starts_with("--")) continue;
    const auto equal = arg.find('=');
    const auto name = arg.substr(2, equal - 2);
    if (std::ranges::find(valueOptions, name) == std::end(valueOptions)) continue;
    std::string_view value;
    if (equal != std::string_view::npos) {
      value = arg.substr(equal + 1);
    } else if (i + 1 < input.size()) {
      value = input[++i];
      args.push_back(value);
    }
    if (name == "engine") engines.emplace_back(value);
    if (name == "format") formats.emplace_back(value);
  }
  return parser.parse(args);
}

int integerOption(const nuski::CliResult &options, std::string_view name, int fallback) {
  const auto text = options.value(name);
  if (!text) return fallback;
  int value = 0;
  const auto end = text->data() + text->size();
  const auto result = std::from_chars(text->data(), end, value);
  return result.ec == std::errc{} && result.ptr == end ? value : -1;
}

bool ensureAgent(std::string *error) {
  // Probe into a local string: a cold-start ping is expected to fail, and its
  // "agent not listening" error must not leak into the caller's error slot.
  std::string probeError;
  const std::string server = Paths::agentServerName();
  const JsonObj ping = blockingRpcCall(server, "agent.ping", {}, 300, &probeError);
  if (!ping.empty()) {
    const std::string agentVersion = jsonStr(ping, "version");
    if (agentVersion == CYBERSNAPPER_VERSION) return true;
    if (Platform::hasEnv("CYBERSNAPPER_NO_AUTOSTART") || agentVersion.empty() || agentVersion.front() < '0' ||
        agentVersion.front() > '9' || Platform::compareVersions(CYBERSNAPPER_VERSION, agentVersion) <= 0) {
      if (error) *error = "CLI " CYBERSNAPPER_VERSION " cannot use background service " + agentVersion;
      return false;
    }

    probeError.clear();
    const JsonObj status = blockingRpcCall(server, "agent.status", {}, 1000, &probeError);
    if (status.empty() || jsonInt(status, "activeJobs") > 0 || jsonInt(status, "queuedJobs") > 0 ||
        jsonBool(status, "browserOperations") || jsonInt(status, "queuedBrowserOperations") > 0) {
      if (error) {
        *error = "Background service " + agentVersion +
                 " is busy; let its operations finish before using CLI " CYBERSNAPPER_VERSION;
      }
      return false;
    }

    probeError.clear();
    if (blockingRpcCall(server, "agent.stop", {{"force", false}}, 1000, &probeError).empty()) {
      if (error) *error = "Could not stop background service " + agentVersion + ": " + probeError;
      return false;
    }
    bool stopped = false;
    for (int attempt = 0; attempt < 30; ++attempt) {
      std::this_thread::sleep_for(100ms);
      std::string ignored;
      if (blockingRpcCall(server, "agent.ping", {}, 100, &ignored).empty()) {
        stopped = true;
        break;
      }
    }
    if (!stopped) {
      if (error) *error = "Background service " + agentVersion + " did not stop in time";
      return false;
    }
  }
  if (Platform::hasEnv("CYBERSNAPPER_NO_AUTOSTART")) {
    if (error) *error = probeError;
    return false;
  }
  if (!nuski::core::Process::spawnDetached(utf8Path(Paths::agentExecutable()), {"--headless"})) {
    if (error) *error = "Could not launch " + Paths::agentExecutable();
    return false;
  }
  for (int attempt = 0; attempt < 30; ++attempt) {
    std::this_thread::sleep_for(100ms);
    std::string ignored;
    const JsonObj started = blockingRpcCall(server, "agent.ping", {}, 300, &ignored);
    if (!started.empty() && jsonStr(started, "version") == CYBERSNAPPER_VERSION) return true;
  }
  if (error) *error = "Timed out waiting for CyberSnapper agent";
  return false;
}

JsonObj invoke(const std::string &method, const JsonObj &params, std::string *error) {
  return blockingRpcCall(Paths::agentServerName(), method, params, 10000, error);
}

bool terminalBrowserState(const std::string &state) {
  return oneOf(state, {"ready", "not_downloaded", "downloaded_unavailable", "failed", "cancelled"});
}

JsonObj waitForBrowserOperation(const std::string &installId, bool json, std::string *error) {
  std::signal(SIGINT, interruptHandler);
  std::string previousLine;
  bool cancelSent = false;
  while (error->empty()) {
    const JsonObj response = invoke("browser.install.get", {{"installId", installId}}, error);
    const JsonObj install = jsonObj(response, "install");
    const std::string state = jsonStr(install, "state");
    const std::string phase = jsonStr(install, "phase");
    const int percent = jsonInt(install, "percent", -1);
    const auto line = (phase.empty() ? state : phase) +
                      (percent >= 0 ? " " + std::to_string(percent) + "%" : std::string{}) + " — " +
                      jsonStr(install, "message");
    if (!json && line != previousLine) {
      std::cout << line << std::endl;
      previousLine = line;
    }
    if (terminalBrowserState(state)) return response;
    if (interrupted.test() && !cancelSent) {
      std::string cancelError;
      invoke("browser.install.cancel", {{"installId", installId}}, &cancelError);
      cancelSent = true;
    }
    std::this_thread::sleep_for(250ms);
  }
  return {};
}

std::vector<std::string> fileLines(const std::string &path, std::string *error) {
  auto data = Platform::readFileBytes(utf8Path(path), error);
  if (!data) return {};
  if (data->starts_with("\xef\xbb\xbf")) data->erase(0, 3);
  std::vector<std::string> result;
  for (const auto &line : Platform::splitLines(*data)) {
    const auto value = Platform::trim(line);
    if (!value.empty() && !value.starts_with('#')) result.push_back(value);
  }
  return result;
}

void printJobLine(const JsonObj &job) {
  std::cout << jsonStr(job, "id") << "  " << std::left << std::setw(11) << jsonStr(job, "status") << "  "
            << jsonStr(job, "createdAt") << "  " << jsonInt(job, "completedArtifacts") << " completed, "
            << jsonInt(job, "failedArtifacts") << " failed\n";
}

} // namespace

int main(int argc, char **argv) {
  // Packaging probes the executable without starting or contacting the agent.
  if (argc == 2 && std::strcmp(argv[1], "--version") == 0) {
    std::printf("cybersnapper-cli %s\n", CYBERSNAPPER_VERSION);
    return 0;
  }

  std::vector<std::string> engines, formats;
  const auto options = parseOptions(commandArguments(argc, argv), engines, formats);
  if (!options) {
    std::cerr << "cybersnapper-cli: " << options.error << '\n';
    return 2;
  }
  if (options.versionRequested()) {
    std::printf("cybersnapper-cli %s\n", CYBERSNAPPER_VERSION);
    return 0;
  }
  if (options.helpRequested() || options.positionals.empty()) {
    printHelp();
    return options.helpRequested() ? 0 : 2;
  }
  const auto command = Platform::toLowerAscii(options.positionals.front());
  const std::vector<std::string> arguments(options.positionals.begin() + 1, options.positionals.end());
  const bool json = options.has("json");
  const auto project = options.value("project").value_or("");
  const auto profileId = options.value("profile").value_or("default");
  const auto timeout = integerOption(options, "timeout", 60);
  const auto limit = integerOption(options, "limit", 50);
  const auto revision = integerOption(options, "revision", 0);
  if (timeout < 1 || timeout > 600 || limit < 0 || revision < 0) {
    std::cerr << "cybersnapper-cli: invalid --timeout, --limit or --revision value\n";
    return 2;
  }
  std::string error;
  if (!ensureAgent(&error)) {
    if (json)
      printJson(JsonObj{{"error", error}});
    else
      std::cerr << "cybersnapper-cli: " << error << '\n';
    return 1;
  }

  JsonObj result;
  if (command == "capture") {
    std::vector<std::string> urls = arguments;
    if (auto file = options.value("file")) {
      const auto lines = fileLines(std::string(*file), &error);
      urls.insert(urls.end(), lines.begin(), lines.end());
    }
    if (!error.empty() || (urls.empty() && !options.has("target-set"))) {
      std::cerr << "cybersnapper-cli: " << (error.empty() ? "provide URLs or --target-set" : error) << '\n';
      return 2;
    }
    JsonObj params{{"projectId", project},
                   {"profileId", profileId},
                   {"urls", stringListToJson(urls)},
                   {"targetSetId", options.value("target-set").value_or("")},
                   {"source", "cli"}};
    JsonObj profile;
    if (!engines.empty()) profile["engines"] = stringListToJson(engines);
    if (!formats.empty()) profile["formats"] = stringListToJson(formats);
    if (auto mode = options.value("mode")) profile["captureMode"] = *mode;
    if (auto selector = options.value("selector")) profile["elementSelector"] = *selector;
    if (auto theme = options.value("theme")) profile["colorScheme"] = *theme;
    if (options.has("timeout")) profile["navigationTimeoutSeconds"] = timeout;
    if (!profile.empty()) {
      auto fetched = invoke("profile.get", {{"projectId", project}, {"profileId", profileId}}, &error);
      profile.merge(jsonObj(fetched, "profile"));
      params["profile"] = std::move(profile);
    }
    if (error.empty()) result = invoke("job.submit", params, &error);
    if (error.empty() && !options.has("no-wait")) {
      const std::string jobId = jsonStr(result, "jobId");
      if (!json) std::cout << "Queued " << jobId << std::endl;
      std::signal(SIGINT, interruptHandler);
      std::string previousStatus;
      bool cancelSent = false;
      while (error.empty()) {
        const JsonObj response = invoke("job.get", {{"jobId", jobId}}, &error);
        const JsonObj job = jsonObj(response, "job");
        const std::string status = jsonStr(job, "status");
        if (!json && status != previousStatus) {
          std::cout << status << " — " << jsonInt(job, "completedArtifacts") << " completed, "
                    << jsonInt(job, "failedArtifacts") << " failed" << std::endl;
          previousStatus = status;
        }
        if (oneOf(status, {"succeeded", "partial", "failed", "cancelled", "interrupted"})) {
          result = response;
          break;
        }
        if (interrupted.test() && !cancelSent) {
          std::string cancelError;
          invoke("job.cancel", {{"jobId", jobId}}, &cancelError);
          cancelSent = true;
        }
        std::this_thread::sleep_for(500ms);
      }
    }
  } else if (command == "jobs") {
    result = invoke("job.list", {{"projectId", project}, {"limit", limit}}, &error);
  } else if (command == "job") {
    if (arguments.size() < 2) {
      std::cerr << "Usage: cybersnapper-cli job <show|cancel|retry> <job-id>\n";
      return 2;
    }
    const std::string action = arguments.at(0);
    const std::string method = action == "show"     ? "job.get"
                               : action == "cancel" ? "job.cancel"
                               : action == "retry"  ? "job.retry"
                                                    : std::string{};
    if (method.empty()) {
      std::cerr << "Unknown job action: " << action << '\n';
      return 2;
    }
    result = invoke(method, {{"jobId", arguments.at(1)}}, &error);
  } else if (command == "projects") {
    if (arguments.empty() || arguments.front() == "list")
      result = invoke("project.list", {}, &error);
    else if (arguments.front() == "open" && arguments.size() >= 2)
      result = invoke("project.open", {{"root", arguments.at(1)}}, &error);
    else if (arguments.front() == "create" && arguments.size() >= 2) {
      result =
          invoke("project.create",
                 {{"root", arguments.at(1)}, {"name", arguments.size() > 2 ? arguments[2] : ""}}, &error);
    } else {
      std::cerr << "Usage: cybersnapper-cli projects [list|open <folder>|create <folder> [name]]\n";
      return 2;
    }
  } else if (command == "targets") {
    const std::string action = arguments.empty() ? "list" : arguments.front();
    if (action == "list")
      result = invoke("targetSet.list", {{"projectId", project}}, &error);
    else if (action == "show" && arguments.size() >= 2)
      result = invoke("targetSet.get", {{"projectId", project}, {"targetSetId", arguments.at(1)}}, &error);
    else {
      std::cerr << "Usage: cybersnapper-cli targets [list|show <target-set-id>]\n";
      return 2;
    }
  } else if (command == "review") {
    const std::string action = arguments.empty() ? "list" : arguments.front();
    if (action == "list")
      result = invoke("comparison.list", {{"projectId", project}}, &error);
    else if (oneOf(action, {"accept", "ignore", "reset"}) && arguments.size() >= 2) {
      const std::string status = action == "accept"   ? "accepted"
                                 : action == "ignore" ? "ignored"
                                                      : "unreviewed";
      JsonObj params{{"projectId", project}, {"comparisonId", arguments.at(1)}, {"status", status}};
      if (options.has("revision")) params["expectedRevision"] = revision;
      result = invoke("comparison.review.set", params, &error);
    } else {
      std::cerr << "Usage: cybersnapper-cli review [list|accept|ignore|reset <comparison-id>]\n";
      return 2;
    }
  } else if (command == "schedules") {
    if (arguments.empty() || arguments.front() == "list") {
      result = invoke("schedule.list", {{"projectId", project}}, &error);
    } else if (arguments.front() == "run" && arguments.size() >= 2) {
      result = invoke("schedule.runNow", {{"projectId", project}, {"scheduleId", arguments.at(1)}}, &error);
    } else {
      std::cerr << "Usage: cybersnapper-cli schedules [list|run <schedule-id>]\n";
      return 2;
    }
  } else if (command == "browsers") {
    const std::string action = arguments.empty() ? "status" : Platform::toLowerAscii(arguments.front());
    if (action == "status") {
      result = invoke("browser.status", {}, &error);
    } else if ((action == "install" || action == "verify") && arguments.size() >= 2) {
      const std::string method = action == "install" ? "browser.install" : "browser.verify";
      JsonObj params{{"engine", arguments.at(1)}};
      if (action == "install") params["force"] = options.has("force");
      result = invoke(method, params, &error);
      const bool shouldWait = action == "verify" || options.has("wait");
      if (error.empty() && shouldWait) {
        result = waitForBrowserOperation(jsonStr(result, "installId"), json, &error);
      }
    } else if (action == "cancel" && arguments.size() >= 2) {
      result = invoke("browser.install.cancel", {{"installId", arguments.at(1)}}, &error);
    } else {
      std::cerr << "Usage: cybersnapper-cli browsers [status|install <engine> [--force] [--wait]|verify "
                   "<engine>|cancel <install-id>]\n";
      return 2;
    }
  } else if (command == "api") {
    const std::string action = arguments.empty() ? "status" : arguments.front();
    if (action == "status")
      result = invoke("api.status", {}, &error);
    else if (action == "enable" || action == "disable")
      result = invoke("api.setEnabled", {{"enabled", action == "enable"}}, &error);
    else if (action == "token")
      result = invoke("api.regenerateToken", {}, &error);
    else {
      std::cerr << "Usage: cybersnapper-cli api [status|enable|disable|token]\n";
      return 2;
    }
  } else if (command == "agent") {
    const std::string action = arguments.empty() ? "status" : arguments.front();
    if (action == "status")
      result = invoke("agent.status", {}, &error);
    else if (action == "stop")
      result = invoke("agent.stop", {{"force", options.has("force")}}, &error);
    else {
      std::cerr << "Usage: cybersnapper-cli agent [status|stop]\n";
      return 2;
    }
  } else {
    std::cerr << "Unknown command: " << command << '\n';
    return 2;
  }

  if (!error.empty()) {
    if (json)
      printJson(JsonObj{{"error", error}});
    else
      std::cerr << "cybersnapper-cli: " << error << '\n';
    return 1;
  }
  if (json) {
    printJson(result);
  } else if (command == "jobs") {
    for (const auto &value : jsonArr(result, "jobs"))
      printJobLine(jsonValObj(value));
  } else {
    printJson(result);
  }
  if (command == "capture") {
    const std::string status = jsonStr(jsonObj(result, "job"), "status", jsonStr(result, "status"));
    return oneOf(status, {"failed", "partial", "cancelled", "interrupted"}) ? 1 : 0;
  }
  if (command == "browsers") {
    const std::string state = jsonStr(jsonObj(result, "install"), "state");
    if (!state.empty() && state != "ready") return 1;
  }
  return 0;
}
