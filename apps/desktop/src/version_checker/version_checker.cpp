/*
 * @Author: DI JUNKUN
 * @Date: 2025-11-11
 * Copyright (c) 2025 by DI JUNKUN, All Rights Reserved.
 */

#include "version_checker.h"
#include "platform/desktop_product.h"

#include <httplib.h>
#include <nlohmann/json.hpp>

#include "rd_log.h"
#include "linux_update_download.h"
#ifndef __OHOS__
#include "updater/update_core.h"
#include "updater/update_platform.h"
#endif

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace crossdesk {

namespace {

void LogHttpError(const httplib::Result& result) {
  LOG_WARN("Failed to fetch update metadata: error={}, message={}",
           static_cast<int>(result.error()), httplib::to_string(result.error()));
#ifdef CPPHTTPLIB_OPENSSL_SUPPORT
  LOG_WARN("Update metadata SSL error={}, OpenSSL error={}", result.ssl_error(),
           result.ssl_openssl_error());
#endif
}

#if defined(CPPHTTPLIB_OPENSSL_SUPPORT) && defined(__linux__)
bool PathExists(const std::string& path) {
  if (path.empty()) {
    return false;
  }

  std::error_code ec;
  return std::filesystem::exists(path, ec);
}

std::string GetEnvPathIfExists(const char* key) {
  const char* value = std::getenv(key);
  if (!value) {
    return "";
  }

  const std::string path = value;
  return PathExists(path) ? path : "";
}

std::string FindFirstExistingPath(
    const std::vector<std::string>& candidates) {
  for (const auto& candidate : candidates) {
    if (PathExists(candidate)) {
      return candidate;
    }
  }
  return "";
}

void ConfigureLinuxCaCerts(httplib::Client* cli) {
  const std::string ca_file = [&]() {
    const std::string env_path = GetEnvPathIfExists("SSL_CERT_FILE");
    if (!env_path.empty()) {
      return env_path;
    }

    return FindFirstExistingPath({
        "/etc/ssl/certs/ca-certificates.crt",
        "/etc/pki/tls/certs/ca-bundle.crt",
        "/etc/ssl/cert.pem",
        "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem",
    });
  }();

  const std::string ca_dir = [&]() {
    const std::string env_path = GetEnvPathIfExists("SSL_CERT_DIR");
    if (!env_path.empty()) {
      return env_path;
    }

    return FindFirstExistingPath({
        "/etc/ssl/certs",
        "/etc/pki/tls/certs",
        "/etc/openssl/certs",
    });
  }();

  if (ca_file.empty() && ca_dir.empty()) {
    LOG_WARN("No Linux CA bundle found for version.json request; relying on OpenSSL defaults");
    return;
  }

  cli->set_ca_cert_path(ca_file, ca_dir);
  LOG_DEBUG("Configured version.json TLS CA bundle: file={}, dir={}",
            ca_file.empty() ? "<none>" : ca_file,
            ca_dir.empty() ? "<none>" : ca_dir);
}
#endif

}  // namespace

#ifdef _WIN32
VerifiedInstaller DownloadDeskXRelease(const VersionInfo& info,
    const std::filesystem::path& directory, std::atomic<int>& progress,
    const std::atomic<bool>& cancel) {
  namespace fs = std::filesystem;
  if (info.download_sha256.size() != 64 || !info.download_size || info.download_size > 2ULL * 1024 * 1024 * 1024 ||
      info.download_url.find(DESKTOP_RELEASES_URL "/download/") != 0)
    throw std::runtime_error("Invalid release asset");
  const auto filename = info.download_url.substr(info.download_url.rfind('/') + 1);
  fs::create_directories(directory);
  const auto destination = directory / filename;
  const auto temporary = directory / (updater::RandomId() + ".part");
  try {
    std::ofstream file(temporary, std::ios::binary);
    if (!file) throw std::runtime_error("Cannot create download");
    auto url = info.download_url;
    unsigned long long received = 0;
    for (int hop = 0; hop < 5; ++hop) {
      const auto slash = url.find('/', 8);
      const auto origin = url.substr(0, slash);
      if ((origin != "https://github.com" && origin != "https://release-assets.githubusercontent.com" &&
           origin != "https://objects.githubusercontent.com") || slash == std::string::npos)
        throw std::runtime_error("Invalid release redirect");
      httplib::Client client(origin);
      client.set_connection_timeout(10);
      client.set_read_timeout(30);
      client.set_max_timeout(1800000);
      bool redirect = false;
      const auto res = client.Get(url.substr(slash),
          [&](const httplib::Response& headers) {
            redirect = headers.status >= 300 && headers.status < 400;
            return !cancel && (redirect || headers.status == 200);
          }, [&](const char* bytes, size_t count) {
            if (cancel) return false;
            if (redirect) return true;
            if (count > info.download_size - received) return false;
            file.write(bytes, count);
            received += count;
            progress = static_cast<int>(received * 100 / info.download_size);
            return file.good();
          });
      if (!res || cancel) throw std::runtime_error("Release download interrupted");
      if (!redirect) break;
      url = res->get_header_value("Location");
    }
    file.close();
    if (!file || received != info.download_size || cancel) throw std::runtime_error("Incomplete release");
    fs::rename(temporary, destination);
    VerifiedInstaller installer{destination, updater::PinHelper(destination)};
    updater::Artifact artifact;
    artifact.size = info.download_size;
    artifact.sha256 = info.download_sha256;
    try {
      updater::VerifyPackage(destination, artifact);
    } catch (...) {
      installer.file_lock.reset();
      std::error_code ignored;
      fs::remove(destination, ignored);
      throw;
    }
    return installer;
  } catch (...) {
    std::error_code ignored;
    fs::remove(temporary, ignored);
    throw;
  }
}
#endif

std::optional<VersionInfo> CheckUpdate() {
#ifdef _WIN32
  httplib::Client cli("https://api.github.com");
#else
  httplib::Client cli("https://version.crossdesk.cn");
#endif

  cli.set_connection_timeout(5);
  cli.set_read_timeout(5);
  cli.set_write_timeout(5);
  cli.set_max_timeout(15000);
  cli.set_follow_location(true);

#if defined(CPPHTTPLIB_OPENSSL_SUPPORT) && defined(__linux__)
  ConfigureLinuxCaCerts(&cli);
#endif

#ifdef _WIN32
  auto res = cli.Get("/repos/" DESKX_GITHUB_REPO "/releases/latest",
                     {{"User-Agent", "DeskX-UpdateChecker"},
                      {"Accept", "application/vnd.github+json"}});
#else
  auto res = cli.Get("/version.json");
#endif
  if (res) {
    if (res->status == 200) {
      try {
        const auto manifest = nlohmann::json::parse(res->body);
#ifdef _WIN32
        if (manifest.at("draft").get<bool>() || manifest.at("prerelease").get<bool>())
          return std::nullopt;
        const auto tag = manifest.at("tag_name").get<std::string>();
        if (tag.find_first_not_of("vV0123456789.+-") != std::string::npos)
          return std::nullopt;
        auto info = ParseVersionInfo({{"version", tag},
                                      {"releaseName", manifest.value("name", nlohmann::json{})},
                                      {"releaseNotes", manifest.value("body", nlohmann::json{})}});
        if (!info) return std::nullopt;
        const std::string filename = "deskx-win-x64-" + tag + ".exe";
        const std::string url = DESKTOP_RELEASES_URL "/download/" + tag + "/" + filename;
        for (const auto& asset : manifest.at("assets")) {
          if (asset.value("name", "") == filename && asset.value("state", "") == "uploaded" &&
              asset.value("browser_download_url", "") == url) {
            info->download_size = asset.at("size").get<unsigned long long>();
            const auto digest = asset.value("digest", nlohmann::json{});
            if (digest.is_string()) {
              const auto value = digest.get<std::string>();
              if (value.compare(0, 7, "sha256:") == 0) info->download_sha256 = value.substr(7);
            }
            info->download_url = url;
            return info;
          }
        }
        LOG_WARN("DeskX release {} is missing {}", tag, filename);
        return std::nullopt;
#else
        auto info = ParseVersionInfo(manifest);
        if (info) {
#if defined(__OHOS__)
          // A Linux package cannot be installed by Harmony's package manager.
          // Until the manifest has a Harmony artifact, use the release website.
          info->download_url = "https://crossdesk.cn";
#elif defined(__linux__)
          std::string architecture;
#if defined(__x86_64__)
          architecture = "amd64";
#elif defined(__aarch64__)
          architecture = "arm64";
#endif
          std::error_code error;
          const auto executable = std::filesystem::read_symlink("/proc/self/exe", error);
          info->download_url = LinuxUpdateDownloadUrl(
              manifest, *info, architecture,
              error ? std::filesystem::path{} : executable.parent_path());
#endif
#ifndef __OHOS__
          const auto platform = updater::PlatformKey(updater::ExecutablePath(),
#if CROSSDESK_PORTABLE
                                                     true
#else
                                                     false
#endif
          );
#if !defined(__linux__)
          info->download_url = updater::DownloadUrl(manifest.dump(), platform, info->version);
#endif
#if !CROSSDESK_PORTABLE
          if (updater::DownloadUrl(manifest.dump(), platform, info->version) != "https://crossdesk.cn")
            info->update_envelope = updater::SignedDownload(manifest.dump(), platform);
#endif
#endif
          LOG_INFO("Fetched version.json: latest_version={}, releaseDate={}, patch={}",
                   info->version, info->release_date, info->patch);
        } else {
          LOG_WARN("version.json does not contain a valid version");
        }
        return info;
#endif
      } catch (const std::exception& e) {
        LOG_WARN("Failed to parse update metadata: {}", e.what());
        return std::nullopt;
      }
    } else {
      LOG_WARN("Failed to fetch update metadata: HTTP status={}", res->status);
      return std::nullopt;
    }
  } else {
    LogHttpError(res);
    return std::nullopt;
  }
}

}  // namespace crossdesk
