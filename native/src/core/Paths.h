#pragma once

#include <string>

namespace CyberSnapper::Paths {

std::string appConfigDir();
std::string appDataDir();
std::string cacheDir();
std::string runtimeDir();
std::string defaultProjectRoot();
std::string agentServerName();
std::string agentExecutable();
std::string guiExecutable();
std::string workerEntry();
std::string nodeExecutable();
std::string browserCacheDir();
bool ensureDirectory(const std::string &path, std::string *error = nullptr);

} // namespace CyberSnapper::Paths
