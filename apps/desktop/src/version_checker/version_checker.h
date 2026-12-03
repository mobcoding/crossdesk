/*
 * @Author: DI JUNKUN
 * @Date: 2025-11-11
 * Copyright (c) 2025 by DI JUNKUN, All Rights Reserved.
 */

#ifndef _VERSION_CHECKER_H_
#define _VERSION_CHECKER_H_

#include <nlohmann/json_fwd.hpp>
#include <app_version.h>
#ifdef _WIN32
#include <atomic>
#include <filesystem>
#include <memory>
#endif

namespace crossdesk {

std::optional<VersionInfo> ParseVersionInfo(const nlohmann::json& json);
std::optional<VersionInfo> CheckUpdate();
#ifdef _WIN32
struct VerifiedInstaller {
  std::filesystem::path path;
  std::shared_ptr<void> file_lock;
};
VerifiedInstaller DownloadDeskXRelease(const VersionInfo& info,
    const std::filesystem::path& directory, std::atomic<int>& progress,
    const std::atomic<bool>& cancel);
#endif

}  // namespace crossdesk

#endif
