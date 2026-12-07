#pragma once

#include "settings.hpp"
#include "filesystem_semantics.hpp"

#include <windows.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace feathercast::settings_io {

struct LoadResult {
  feathercast::settings::Settings value;
  feathercast::settings::ParseStatus status =
      feathercast::settings::ParseStatus::Missing;
  std::filesystem::path preservedPath;
  bool persistenceAllowed = true;
  std::wstring message;
};

inline bool SaveSettingsFile(
    const std::filesystem::path& settingsPath,
    const feathercast::settings::Settings& settings,
    std::wstring* errorMessage = nullptr) {
  std::error_code ec;
  std::filesystem::create_directories(settingsPath.parent_path(), ec);
  if (ec) {
    if (errorMessage) {
      *errorMessage = L"Could not create the settings directory.";
    }
    return false;
  }

  using feathercast::filesystem_semantics::ReplaceStatus;
  const auto status = feathercast::filesystem_semantics::ReplaceFileDurably(
      settingsPath, feathercast::settings::SerializeSettings(settings));
  if (status == ReplaceStatus::Replaced) return true;
  if (errorMessage) {
    *errorMessage =
        status == ReplaceStatus::CreateFailed
            ? L"Could not open the temporary settings file."
        : status == ReplaceStatus::WriteFailed
            ? L"Could not finish writing settings."
            : L"Could not replace settings.json.";
  }
  return false;
}

inline std::filesystem::path InvalidBackupPath(
    const std::filesystem::path& settingsPath) {
  const auto timestamp = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::system_clock::now().time_since_epoch())
                             .count();
  std::filesystem::path backup = settingsPath;
  backup += L".invalid-" + std::to_wstring(timestamp);
  return backup;
}

inline LoadResult LoadSettingsFile(const std::filesystem::path& settingsPath) {
  LoadResult result;
  std::error_code ec;
  const bool exists = std::filesystem::exists(settingsPath, ec);
  const auto presence =
      feathercast::filesystem_semantics::ClassifyPresence(exists, ec);
  if (presence == feathercast::filesystem_semantics::Presence::Error) {
    result.status = feathercast::settings::ParseStatus::Invalid;
    result.persistenceAllowed = false;
    result.message = L"FeatherCast could not inspect settings.json. "
                     L"Automatic settings saves are disabled.";
    return result;
  }
  if (presence == feathercast::filesystem_semantics::Presence::Missing) {
    result.status = feathercast::settings::ParseStatus::Missing;
    return result;
  }

  std::string contents;
  {
    std::ifstream file(settingsPath, std::ios::binary);
    if (!file) {
      result.status = feathercast::settings::ParseStatus::Invalid;
      result.persistenceAllowed = false;
      result.message = L"FeatherCast could not read settings.json. "
                       L"Automatic settings saves are disabled.";
      return result;
    }
    file.seekg(0, std::ios::end);
    const std::streamoff size = file.tellg();
    if (size >= 0) {
      file.seekg(0, std::ios::beg);
      if (size > 0) {
        contents.resize(static_cast<std::size_t>(size));
        file.read(contents.data(), size);
        contents.resize(static_cast<std::size_t>(file.gcount()));
      }
    } else {
      file.clear();
      std::ostringstream buffer;
      buffer << file.rdbuf();
      contents = buffer.str();
    }
    if (!file.good() && !file.eof()) {
      result.status = feathercast::settings::ParseStatus::Invalid;
      result.persistenceAllowed = false;
      result.message = L"FeatherCast could not finish reading settings.json. "
                       L"Automatic settings saves are disabled.";
      return result;
    }
  }

  const auto parsed = feathercast::settings::ParseSettingsDocument(contents);
  result.value = parsed.value;
  result.status =
      parsed.status == feathercast::settings::ParseStatus::Missing
          ? feathercast::settings::ParseStatus::Invalid
          : parsed.status;
  if (result.status ==
      feathercast::settings::ParseStatus::UnsupportedVersion) {
    result.persistenceAllowed = false;
    result.message =
        L"settings.json was written by a newer FeatherCast version "
        L"(schema " +
        std::to_wstring(parsed.documentVersion) +
        L"). Defaults are active and automatic settings saves are disabled "
        L"to preserve the file.";
    return result;
  }
  if (result.status != feathercast::settings::ParseStatus::Invalid) return result;

  const auto backup = InvalidBackupPath(settingsPath);
  std::filesystem::rename(settingsPath, backup, ec);
  if (!ec) {
    result.preservedPath = backup;
    result.message =
        L"FeatherCast found invalid settings and preserved the original file at " +
        backup.wstring() + L". Defaults are active.";
    return result;
  }

  ec.clear();
  std::filesystem::copy_file(settingsPath, backup,
                             std::filesystem::copy_options::none, ec);
  if (!ec) {
    result.preservedPath = backup;
    result.message =
        L"FeatherCast found invalid settings and preserved a copy at " +
        backup.wstring() + L". Defaults are active.";
    return result;
  }

  result.persistenceAllowed = false;
  result.message =
      L"FeatherCast found invalid settings but could not preserve settings.json. "
      L"Automatic settings saves are disabled to protect the original file.";
  return result;
}

}  // namespace feathercast::settings_io
