#pragma once

#include "extension_protocol.hpp"
#include "json.hpp"

#include <windows.h>
#include <softpub.h>
#include <wintrust.h>
#include <wincrypt.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cwctype>
#include <filesystem>
#include <fstream>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace feathercast::updater {

struct Version {
  std::array<int, 3> parts{0, 0, 0};
};

struct ReleaseAsset {
  std::wstring name;
  std::wstring browserDownloadUrl;
};

struct ReleaseInfo {
  std::wstring tagName;
  std::wstring name;
  std::wstring htmlUrl;
  bool draft = false;
  bool prerelease = false;
  std::vector<ReleaseAsset> assets;
};

inline std::wstring TrimWide(std::wstring value) {
  auto first = std::find_if_not(value.begin(), value.end(), [](wchar_t ch) { return std::iswspace(ch) != 0; });
  auto last = std::find_if_not(value.rbegin(), value.rend(), [](wchar_t ch) { return std::iswspace(ch) != 0; }).base();
  if (first >= last) return L"";
  return std::wstring(first, last);
}

inline std::wstring LowerWide(std::wstring value) {
  std::transform(value.begin(), value.end(), value.begin(), [](wchar_t ch) {
    return static_cast<wchar_t>(std::towlower(ch));
  });
  return value;
}

inline std::string LowerAscii(std::string value) {
  std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) {
    return static_cast<char>(std::tolower(ch));
  });
  return value;
}

inline bool EndsWithInsensitive(const std::wstring& value, const std::wstring& suffix) {
  const std::wstring lowerValue = LowerWide(value);
  const std::wstring lowerSuffix = LowerWide(suffix);
  return lowerValue.size() >= lowerSuffix.size() &&
         lowerValue.compare(lowerValue.size() - lowerSuffix.size(), lowerSuffix.size(), lowerSuffix) == 0;
}

inline std::optional<std::wstring> Utf8ToWideStrict(std::string_view utf8) {
  if (utf8.empty()) return std::wstring{};
  if (utf8.size() > static_cast<std::size_t>((std::numeric_limits<int>::max)())) {
    return std::nullopt;
  }
  const int needed = MultiByteToWideChar(
      CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
      static_cast<int>(utf8.size()), nullptr, 0);
  if (needed <= 0) return std::nullopt;
  std::wstring wide(static_cast<std::size_t>(needed), L'\0');
  if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
                          static_cast<int>(utf8.size()), wide.data(),
                          needed) != needed) {
    return std::nullopt;
  }
  return wide;
}

inline bool IsHttpsUrl(std::string_view url) {
  if (url.size() <= 8) return false;
  auto lowerAscii = [](char ch) -> char {
    return (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : ch;
  };
  if (lowerAscii(url[0]) != 'h' || lowerAscii(url[1]) != 't' ||
      lowerAscii(url[2]) != 't' || lowerAscii(url[3]) != 'p' ||
      lowerAscii(url[4]) != 's' || url[5] != ':' || url[6] != '/' ||
      url[7] != '/') {
    return false;
  }
  const unsigned char hostFirst = static_cast<unsigned char>(url[8]);
  if (hostFirst <= 0x20 || hostFirst == 0x7F || hostFirst == '/' ||
      hostFirst == '?' || hostFirst == '#' || hostFirst == '@') {
    return false;
  }
  for (const char ch : url) {
    const unsigned char byte = static_cast<unsigned char>(ch);
    if (byte <= 0x20 || byte == 0x7F) return false;
  }
  return true;
}

inline std::optional<Version> ParseVersion(std::wstring_view value) {
  while (!value.empty() && std::iswspace(value.front()) != 0) value.remove_prefix(1);
  while (!value.empty() && std::iswspace(value.back()) != 0) value.remove_suffix(1);
  if (!value.empty() && (value.front() == L'v' || value.front() == L'V')) {
    value.remove_prefix(1);
  }
  if (value.empty() || value.back() == L'.') return std::nullopt;

  Version version;
  size_t part = 0;
  size_t start = 0;
  while (start < value.size() && part < version.parts.size()) {
    const size_t dot = value.find(L'.', start);
    const size_t end = dot == std::wstring_view::npos ? value.size() : dot;
    if (end == start) return std::nullopt;

    int parsed = 0;
    for (size_t i = start; i < end; ++i) {
      if (value[i] < L'0' || value[i] > L'9') return std::nullopt;
      const int digit = static_cast<int>(value[i] - L'0');
      // Tags come from the network; an oversized part must not overflow.
      if (parsed > (std::numeric_limits<int>::max() - digit) / 10) return std::nullopt;
      parsed = parsed * 10 + digit;
    }
    version.parts[part++] = parsed;

    if (dot == std::wstring_view::npos) {
      start = value.size();
      break;
    }
    if (part == version.parts.size()) return std::nullopt;
    start = dot + 1;
  }

  if (part == 0 || start < value.size()) return std::nullopt;
  return version;
}

inline int CompareVersions(const Version& left, const Version& right) {
  for (size_t i = 0; i < left.parts.size(); ++i) {
    if (left.parts[i] < right.parts[i]) return -1;
    if (left.parts[i] > right.parts[i]) return 1;
  }
  return 0;
}

inline int CompareVersionStrings(const std::wstring& left, const std::wstring& right) {
  const auto parsedLeft = ParseVersion(left);
  const auto parsedRight = ParseVersion(right);
  if (!parsedLeft || !parsedRight) return 0;
  return CompareVersions(*parsedLeft, *parsedRight);
}

inline bool IsNewerVersion(const std::wstring& currentVersion, const std::wstring& candidateTag) {
  const auto current = ParseVersion(currentVersion);
  const auto candidate = ParseVersion(candidateTag);
  return current && candidate && CompareVersions(*candidate, *current) > 0;
}

inline std::wstring AssetVersionFromTag(std::wstring tagName) {
  tagName = TrimWide(std::move(tagName));
  if (!tagName.empty() && (tagName.front() == L'v' || tagName.front() == L'V')) tagName.erase(tagName.begin());
  return tagName;
}

inline std::optional<std::filesystem::path> InstalledRootFromExecutable(
    const std::filesystem::path& executable) {
  if (executable.empty()) return std::nullopt;
  if (LowerWide(executable.filename().wstring()) != L"feathercast.exe") {
    return std::nullopt;
  }
  const auto binDirectory = executable.parent_path();
  if (LowerWide(binDirectory.filename().wstring()) != L"bin") {
    return std::nullopt;
  }
  const auto root = binDirectory.parent_path();
  return root.empty() ? std::nullopt
                      : std::optional<std::filesystem::path>(root);
}

inline bool IsInstalledLayout(const std::filesystem::path& installRoot) {
  if (installRoot.empty()) return false;
  std::error_code ec;
  if (!std::filesystem::is_regular_file(installRoot / L"Uninstall.exe", ec)) {
    return false;
  }
  ec.clear();
  return std::filesystem::is_regular_file(
      installRoot / L"bin" / L"FeatherCast.exe", ec);
}

inline std::wstring QuoteWindowsCommandLineArgument(std::wstring_view value) {
  if (value.empty()) return L"\"\"";

  const bool needsQuotes = value.find_first_of(L" \t\n\v\"") !=
                           std::wstring_view::npos;
  if (!needsQuotes) return std::wstring(value);

  std::wstring quoted;
  quoted.reserve(value.size() + 2);
  quoted.push_back(L'\"');
  std::size_t backslashes = 0;
  for (const wchar_t ch : value) {
    if (ch == L'\\') {
      ++backslashes;
      continue;
    }
    if (ch == L'\"') {
      quoted.append(backslashes * 2 + 1, L'\\');
      quoted.push_back(L'\"');
    } else {
      quoted.append(backslashes, L'\\');
      quoted.push_back(ch);
    }
    backslashes = 0;
  }
  quoted.append(backslashes * 2, L'\\');
  quoted.push_back(L'\"');
  return quoted;
}

inline std::wstring NsisInstallDirectoryArgument(
    const std::filesystem::path& installRoot) {
  std::wstring path = installRoot.wstring();
  if (path.empty() || path.find_first_of(L"\"\r\n") != std::wstring::npos) {
    return L"";
  }
  // NSIS takes everything after /D= literally without quotes; trim non-root
  // trailing separators so /D= points cleanly at the directory.
  while (path.size() > 1 && (path.back() == L'\\' || path.back() == L'/')) {
    if (path.size() == 3 && path[1] == L':') break;
    path.pop_back();
  }
  return L"/D=" + path;
}

inline std::optional<ReleaseInfo> ParseGitHubReleaseJson(std::string_view jsonText) {
  const auto root = feathercast::json::Parse(jsonText);
  if (!root || root->type != feathercast::json::Value::Type::Object) {
    return std::nullopt;
  }

  const auto* tagMember = root->Find("tag_name");
  if (!tagMember || tagMember->type != feathercast::json::Value::Type::String ||
      tagMember->str.empty()) {
    return std::nullopt;
  }
  auto tagName = Utf8ToWideStrict(tagMember->str);
  if (!tagName || tagName->empty()) return std::nullopt;

  ReleaseInfo release;
  release.tagName = std::move(*tagName);
  if (const auto* draft = root->Find("draft");
      draft && draft->type == feathercast::json::Value::Type::Bool) {
    release.draft = draft->boolean;
  }
  if (const auto* prerelease = root->Find("prerelease");
      prerelease && prerelease->type == feathercast::json::Value::Type::Bool) {
    release.prerelease = prerelease->boolean;
  }
  if (const auto* name = root->Find("name");
      name && name->type == feathercast::json::Value::Type::String) {
    if (auto wide = Utf8ToWideStrict(name->str)) {
      release.name = std::move(*wide);
    }
  }
  if (const auto* html = root->Find("html_url");
      html && html->type == feathercast::json::Value::Type::String &&
      IsHttpsUrl(html->str)) {
    if (auto wide = Utf8ToWideStrict(html->str)) {
      release.htmlUrl = std::move(*wide);
    }
  }

  if (const auto* assets = root->Find("assets");
      assets && assets->type == feathercast::json::Value::Type::Array) {
    release.assets.reserve(assets->array.size());
    for (const auto& entry : assets->array) {
      if (entry.type != feathercast::json::Value::Type::Object) continue;
      const auto* assetName = entry.Find("name");
      const auto* assetUrl = entry.Find("browser_download_url");
      if (!assetName ||
          assetName->type != feathercast::json::Value::Type::String ||
          assetName->str.empty() || !assetUrl ||
          assetUrl->type != feathercast::json::Value::Type::String ||
          !IsHttpsUrl(assetUrl->str)) {
        continue;
      }
      auto wideName = Utf8ToWideStrict(assetName->str);
      auto wideUrl = Utf8ToWideStrict(assetUrl->str);
      if (!wideName || !wideUrl) continue;
      release.assets.push_back({std::move(*wideName), std::move(*wideUrl)});
    }
  }
  return release;
}

inline bool IsEligibleRelease(const ReleaseInfo& release, const std::wstring& currentVersion) {
  return !release.draft && !release.prerelease && IsNewerVersion(currentVersion, release.tagName);
}

inline std::wstring ExpectedInstallerAssetName(const std::wstring& tagName) {
  return L"FeatherCast-" + AssetVersionFromTag(tagName) + L"-win64.exe";
}

inline std::optional<ReleaseAsset> SelectInstallerAsset(const ReleaseInfo& release) {
  const std::wstring expected = LowerWide(ExpectedInstallerAssetName(release.tagName));
  const std::wstring version = LowerWide(AssetVersionFromTag(release.tagName));

  for (const auto& asset : release.assets) {
    if (LowerWide(asset.name) == expected) return asset;
  }
  for (const auto& asset : release.assets) {
    const std::wstring name = LowerWide(asset.name);
    if (EndsWithInsensitive(asset.name, L".exe") &&
        name.find(L"feathercast") != std::wstring::npos &&
        name.find(version) != std::wstring::npos &&
        name.find(L"win64") != std::wstring::npos) {
      return asset;
    }
  }
  return std::nullopt;
}

inline std::optional<ReleaseAsset> SelectSha256Asset(const ReleaseInfo& release, const ReleaseAsset& installer) {
  const std::wstring exact = LowerWide(installer.name + L".sha256");
  for (const auto& asset : release.assets) {
    if (LowerWide(asset.name) == exact) return asset;
  }

  const std::wstring installerName = LowerWide(installer.name);
  for (const auto& asset : release.assets) {
    const std::wstring name = LowerWide(asset.name);
    if (EndsWithInsensitive(asset.name, L".sha256") && name.find(installerName) != std::wstring::npos) {
      return asset;
    }
  }
  return std::nullopt;
}

inline bool IsHexChar(char ch) {
  return (ch >= '0' && ch <= '9') ||
         (ch >= 'a' && ch <= 'f') ||
         (ch >= 'A' && ch <= 'F');
}

// The first run of exactly 64 hex digits; a longer run (a SHA-512 digest,
// say) is not a SHA-256 and is skipped whole.
inline std::optional<std::string> ExtractSha256Hex(std::string_view text) {
  size_t i = 0;
  while (i < text.size()) {
    if (!IsHexChar(text[i])) {
      ++i;
      continue;
    }
    const size_t start = i;
    while (i < text.size() && IsHexChar(text[i])) ++i;
    if (i - start == 64) return LowerAscii(std::string(text.substr(start, 64)));
  }
  return std::nullopt;
}

// Incremental SHA-256 on top of CryptoAPI, shared by the path and handle
// variants below so both hash exactly the same way.
class Sha256Hasher {
 public:
  Sha256Hasher() {
    if (!CryptAcquireContextW(&provider_, nullptr, MS_ENH_RSA_AES_PROV_W, PROV_RSA_AES, CRYPT_VERIFYCONTEXT) &&
        !CryptAcquireContextW(&provider_, nullptr, nullptr, PROV_RSA_AES, CRYPT_VERIFYCONTEXT)) {
      provider_ = 0;
      return;
    }
    if (!CryptCreateHash(provider_, CALG_SHA_256, 0, 0, &hash_)) hash_ = 0;
  }

  ~Sha256Hasher() {
    if (hash_) CryptDestroyHash(hash_);
    if (provider_) CryptReleaseContext(provider_, 0);
  }

  Sha256Hasher(const Sha256Hasher&) = delete;
  Sha256Hasher& operator=(const Sha256Hasher&) = delete;

  bool Ok() const { return hash_ != 0; }

  bool Update(const void* data, size_t size) {
    if (!hash_) return false;
    const auto* bytes = static_cast<const BYTE*>(data);
    while (size > 0) {
      const DWORD chunk = static_cast<DWORD>((std::min<size_t>)(size, size_t{1} << 30));
      if (!CryptHashData(hash_, bytes, chunk, 0)) return false;
      bytes += chunk;
      size -= chunk;
    }
    return true;
  }

  std::optional<std::string> FinishHex() {
    if (!hash_) return std::nullopt;
    BYTE bytes[32]{};
    DWORD size = static_cast<DWORD>(sizeof(bytes));
    if (!CryptGetHashParam(hash_, HP_HASHVAL, bytes, &size, 0) || size != sizeof(bytes)) {
      return std::nullopt;
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(sizeof(bytes) * 2);
    for (const BYTE byte : bytes) {
      out.push_back(kHex[(byte >> 4) & 0x0F]);
      out.push_back(kHex[byte & 0x0F]);
    }
    return out;
  }

 private:
  HCRYPTPROV provider_ = 0;
  HCRYPTHASH hash_ = 0;
};

inline std::optional<std::string> Sha256FileHex(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) return std::nullopt;

  Sha256Hasher hasher;
  if (!hasher.Ok()) return std::nullopt;

  std::array<char, 64 * 1024> buffer{};
  while (file) {
    file.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
    const std::streamsize read = file.gcount();
    if (read > 0 && !hasher.Update(buffer.data(), static_cast<size_t>(read))) return std::nullopt;
  }
  // A read that stopped for any reason other than end-of-file must not yield a
  // digest of a truncated file.
  if (!file.eof()) return std::nullopt;
  return hasher.FinishHex();
}

inline bool VerifyFileSha256(const std::filesystem::path& path, std::string_view expectedText) {
  const auto expected = ExtractSha256Hex(expectedText);
  const auto actual = Sha256FileHex(path);
  return expected && actual && *expected == *actual;
}

// SHA-256 of an already opened file, read from offset 0 to end of file through
// the handle itself. Lets a caller that holds the installer open (for example
// with FILE_SHARE_READ so nobody can write or replace it) hash the very bytes
// it will later run, instead of re-resolving the path. The handle must be
// opened for synchronous reads (no FILE_FLAG_OVERLAPPED) with GENERIC_READ;
// the file pointer is moved and reset to 0 on success.
inline std::optional<std::string> Sha256HandleHex(HANDLE file) {
  if (file == nullptr || file == INVALID_HANDLE_VALUE) return std::nullopt;
  const LARGE_INTEGER zero{};
  if (!SetFilePointerEx(file, zero, nullptr, FILE_BEGIN)) return std::nullopt;

  Sha256Hasher hasher;
  if (!hasher.Ok()) return std::nullopt;

  std::vector<BYTE> buffer(64 * 1024);
  for (;;) {
    DWORD read = 0;
    if (!ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr)) {
      return std::nullopt;
    }
    if (read == 0) break;
    if (!hasher.Update(buffer.data(), read)) return std::nullopt;
  }
  auto digest = hasher.FinishHex();
  SetFilePointerEx(file, zero, nullptr, FILE_BEGIN);
  return digest;
}

// Handle counterpart of VerifyFileSha256(path, ...). Named differently on
// purpose: HANDLE is void*, so an overload would silently capture wchar_t*.
inline bool VerifyHandleSha256(HANDLE file, std::string_view expectedText) {
  const auto expected = ExtractSha256Hex(expectedText);
  const auto actual = Sha256HandleHex(file);
  return expected && actual && *expected == *actual;
}

// Simple display name (usually the organization) of a certificate.
inline std::optional<std::wstring> CertificatePublisher(PCCERT_CONTEXT certificate) {
  if (!certificate) return std::nullopt;
  const DWORD chars = CertGetNameStringW(certificate, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, nullptr, 0);
  if (chars <= 1) return std::nullopt;
  std::wstring publisher(chars, L'\0');
  CertGetNameStringW(certificate, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, publisher.data(), chars);
  if (!publisher.empty() && publisher.back() == L'\0') publisher.pop_back();
  if (publisher.empty()) return std::nullopt;
  return publisher;
}

// Lowercase hex SHA-256 of the DER-encoded certificate.
inline std::optional<std::wstring> CertificateSha256(PCCERT_CONTEXT certificate) {
  if (!certificate) return std::nullopt;
  BYTE hash[32]{};
  DWORD hashSize = static_cast<DWORD>(sizeof(hash));
  if (!CryptHashCertificate(0, CALG_SHA_256, 0, certificate->pbCertEncoded,
                            certificate->cbCertEncoded, hash, &hashSize) ||
      hashSize != sizeof(hash)) {
    return std::nullopt;
  }
  static constexpr wchar_t kHex[] = L"0123456789abcdef";
  std::wstring out;
  out.reserve(hashSize * 2);
  for (DWORD i = 0; i < hashSize; ++i) {
    out.push_back(kHex[(hash[i] >> 4) & 0x0F]);
    out.push_back(kHex[hash[i] & 0x0F]);
  }
  return out;
}

inline std::optional<std::wstring> AuthenticodePublisher(const std::filesystem::path& path) {
  HCERTSTORE store = nullptr;
  HCRYPTMSG message = nullptr;
  DWORD encoding = 0;
  DWORD contentType = 0;
  DWORD formatType = 0;
  if (!CryptQueryObject(CERT_QUERY_OBJECT_FILE, path.c_str(),
                        CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED_EMBED,
                        CERT_QUERY_FORMAT_FLAG_BINARY, 0, &encoding, &contentType,
                        &formatType, &store, &message, nullptr)) {
    return std::nullopt;
  }
  auto close = [&] {
    if (message) CryptMsgClose(message);
    if (store) CertCloseStore(store, 0);
  };

  DWORD signerSize = 0;
  if (!CryptMsgGetParam(message, CMSG_SIGNER_INFO_PARAM, 0, nullptr, &signerSize) || signerSize == 0) {
    close();
    return std::nullopt;
  }
  std::vector<BYTE> signerBuffer(signerSize);
  if (!CryptMsgGetParam(message, CMSG_SIGNER_INFO_PARAM, 0, signerBuffer.data(), &signerSize)) {
    close();
    return std::nullopt;
  }
  const auto* signer = reinterpret_cast<const CMSG_SIGNER_INFO*>(signerBuffer.data());
  CERT_INFO certificateInfo{};
  certificateInfo.Issuer = signer->Issuer;
  certificateInfo.SerialNumber = signer->SerialNumber;
  PCCERT_CONTEXT certificate = CertFindCertificateInStore(
      store, encoding, 0, CERT_FIND_SUBJECT_CERT, &certificateInfo, nullptr);
  if (!certificate) {
    close();
    return std::nullopt;
  }

  auto publisher = CertificatePublisher(certificate);
  CertFreeCertificateContext(certificate);
  close();
  return publisher;
}

inline std::optional<std::wstring> AuthenticodeSignerSha256(
    const std::filesystem::path& path) {
  HCERTSTORE store = nullptr;
  HCRYPTMSG message = nullptr;
  DWORD encoding = 0;
  DWORD contentType = 0;
  DWORD formatType = 0;
  if (!CryptQueryObject(CERT_QUERY_OBJECT_FILE, path.c_str(),
                        CERT_QUERY_CONTENT_FLAG_PKCS7_SIGNED_EMBED,
                        CERT_QUERY_FORMAT_FLAG_BINARY, 0, &encoding, &contentType,
                        &formatType, &store, &message, nullptr)) {
    return std::nullopt;
  }
  auto close = [&] {
    if (message) CryptMsgClose(message);
    if (store) CertCloseStore(store, 0);
  };

  DWORD signerSize = 0;
  if (!CryptMsgGetParam(message, CMSG_SIGNER_INFO_PARAM, 0, nullptr, &signerSize) ||
      signerSize == 0) {
    close();
    return std::nullopt;
  }
  std::vector<BYTE> signerBuffer(signerSize);
  if (!CryptMsgGetParam(message, CMSG_SIGNER_INFO_PARAM, 0, signerBuffer.data(),
                        &signerSize)) {
    close();
    return std::nullopt;
  }
  const auto* signer =
      reinterpret_cast<const CMSG_SIGNER_INFO*>(signerBuffer.data());
  CERT_INFO certificateInfo{};
  certificateInfo.Issuer = signer->Issuer;
  certificateInfo.SerialNumber = signer->SerialNumber;
  PCCERT_CONTEXT certificate = CertFindCertificateInStore(
      store, encoding, 0, CERT_FIND_SUBJECT_CERT, &certificateInfo, nullptr);
  if (!certificate) {
    close();
    return std::nullopt;
  }

  auto thumbprint = CertificateSha256(certificate);
  CertFreeCertificateContext(certificate);
  close();
  return thumbprint;
}

inline std::vector<std::wstring> ParseSignerThumbprints(
    const std::wstring& configured) {
  std::vector<std::wstring> out;
  std::wstring current;
  auto finish = [&] {
    std::wstring normalized;
    for (const wchar_t ch : current) {
      if (std::iswxdigit(ch)) {
        normalized.push_back(static_cast<wchar_t>(std::towlower(ch)));
      }
    }
    if (normalized.size() == 64) out.push_back(std::move(normalized));
    current.clear();
  };
  for (const wchar_t ch : configured) {
    if (ch == L';' || ch == L',') finish();
    else current.push_back(ch);
  }
  finish();
  return out;
}

inline bool VerifyAuthenticodePublisher(const std::filesystem::path& path,
                                        const std::wstring& expectedPublisher) {
  WINTRUST_FILE_INFO fileInfo{};
  fileInfo.cbStruct = sizeof(fileInfo);
  fileInfo.pcwszFilePath = path.c_str();

  WINTRUST_DATA trustData{};
  trustData.cbStruct = sizeof(trustData);
  trustData.dwUIChoice = WTD_UI_NONE;
  trustData.fdwRevocationChecks = WTD_REVOKE_WHOLECHAIN;
  trustData.dwUnionChoice = WTD_CHOICE_FILE;
  trustData.pFile = &fileInfo;
  trustData.dwStateAction = WTD_STATEACTION_VERIFY;
  trustData.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;

  GUID policy = WINTRUST_ACTION_GENERIC_VERIFY_V2;
  const LONG status = WinVerifyTrust(nullptr, &policy, &trustData);
  trustData.dwStateAction = WTD_STATEACTION_CLOSE;
  WinVerifyTrust(nullptr, &policy, &trustData);
  if (status != ERROR_SUCCESS) return false;
  if (expectedPublisher.empty()) return true;
  const auto publisher = AuthenticodePublisher(path);
  return publisher && LowerWide(*publisher) == LowerWide(expectedPublisher);
}

inline bool VerifyHandleAuthenticodeSigner(
    HANDLE file, const std::filesystem::path& displayPath,
    const std::wstring& expectedPublisher, const std::wstring& allowedThumbprints);

inline bool VerifyAuthenticodeSigner(
    const std::filesystem::path& path, const std::wstring& expectedPublisher,
    const std::wstring& allowedThumbprints) {
  const HANDLE file = CreateFileW(
      path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
      OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return false;
  const bool ok = VerifyHandleAuthenticodeSigner(file, path, expectedPublisher,
                                                 allowedThumbprints);
  CloseHandle(file);
  return ok;
}

// Identity of the certificate that signed a file, as seen by WinVerifyTrust.
struct AuthenticodeSigner {
  std::wstring publisher;           // simple display name of the signing certificate
  std::wstring certificateSha256;   // lowercase hex SHA-256 of the DER signing certificate
};

// Runs the Authenticode policy (same flags as VerifyAuthenticodePublisher) on
// an already opened file and, on success, returns the signer taken from that
// same WinVerifyTrust run. The trust decision and the signer identity are
// therefore about the same bytes, and there is no second open of the path that
// could race with a replacement. `file` needs GENERIC_READ; `displayPath` is
// only the name WinVerifyTrust reports and uses for catalog lookups, the bytes
// always come from the handle.
inline std::optional<AuthenticodeSigner> VerifyHandleAuthenticode(
    HANDLE file, const std::filesystem::path& displayPath) {
  if (file == nullptr || file == INVALID_HANDLE_VALUE) return std::nullopt;

  WINTRUST_FILE_INFO fileInfo{};
  fileInfo.cbStruct = sizeof(fileInfo);
  fileInfo.pcwszFilePath = displayPath.c_str();
  fileInfo.hFile = file;

  WINTRUST_DATA trustData{};
  trustData.cbStruct = sizeof(trustData);
  trustData.dwUIChoice = WTD_UI_NONE;
  trustData.fdwRevocationChecks = WTD_REVOKE_WHOLECHAIN;
  trustData.dwUnionChoice = WTD_CHOICE_FILE;
  trustData.pFile = &fileInfo;
  trustData.dwStateAction = WTD_STATEACTION_VERIFY;
  trustData.dwProvFlags = WTD_CACHE_ONLY_URL_RETRIEVAL;

  GUID policy = WINTRUST_ACTION_GENERIC_VERIFY_V2;
  const LONG status = WinVerifyTrust(nullptr, &policy, &trustData);

  std::optional<AuthenticodeSigner> signer;
  if (status == ERROR_SUCCESS && trustData.hWVTStateData != nullptr) {
    CRYPT_PROVIDER_DATA* provider = WTHelperProvDataFromStateData(trustData.hWVTStateData);
    CRYPT_PROVIDER_SGNR* primary =
        provider ? WTHelperGetProvSignerFromChain(provider, 0, FALSE, 0) : nullptr;
    // Chain element 0 is the end-entity (signing) certificate.
    CRYPT_PROVIDER_CERT* leaf = primary ? WTHelperGetProvCertFromChain(primary, 0) : nullptr;
    if (leaf && leaf->pCert) {
      auto publisher = CertificatePublisher(leaf->pCert);
      auto thumbprint = CertificateSha256(leaf->pCert);
      if (publisher && thumbprint) {
        signer = AuthenticodeSigner{std::move(*publisher), std::move(*thumbprint)};
      }
    }
  }

  trustData.dwStateAction = WTD_STATEACTION_CLOSE;
  WinVerifyTrust(nullptr, &policy, &trustData);
  return signer;
}

// Handle counterpart of VerifyAuthenticodeSigner(path, ...): the signature must
// verify, the publisher must match (when one is configured) and the signing
// certificate must be one of the pinned SHA-256 thumbprints. Everything is
// evaluated on the opened file; see VerifyHandleAuthenticode.
inline bool VerifyHandleAuthenticodeSigner(
    HANDLE file, const std::filesystem::path& displayPath,
    const std::wstring& expectedPublisher, const std::wstring& allowedThumbprints) {
  const auto pins = ParseSignerThumbprints(allowedThumbprints);
  if (pins.empty()) return false;
  const auto signer = VerifyHandleAuthenticode(file, displayPath);
  if (!signer) return false;
  if (!expectedPublisher.empty() &&
      LowerWide(signer->publisher) != LowerWide(expectedPublisher)) {
    return false;
  }
  return std::find(pins.begin(), pins.end(), LowerWide(signer->certificateSha256)) != pins.end();
}

}  // namespace feathercast::updater
