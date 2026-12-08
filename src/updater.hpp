#pragma once

#include "crypto.hpp"
#include "json.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>
#include <shellapi.h>
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "shell32.lib")
#endif

#ifndef CLIENIX_APP_VERSION
#define CLIENIX_APP_VERSION "1.0.3"
#endif

namespace clienix::updater {

struct SemVer {
  int major = 0;
  int minor = 0;
  int patch = 0;

  static SemVer parse(const std::string& raw) {
    std::string s = raw;
    if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) s = s.substr(1);
    SemVer v;
    std::vector<int> nums;
    std::string cur;
    for (char c : s) {
      if (std::isdigit(static_cast<unsigned char>(c))) {
        cur.push_back(c);
      } else if (c == '.' || c == '-' || c == '+') {
        if (!cur.empty()) nums.push_back(std::stoi(cur));
        cur.clear();
        if (c != '.') break;
      } else {
        break;
      }
    }
    if (!cur.empty()) nums.push_back(std::stoi(cur));
    if (nums.size() >= 1) v.major = nums[0];
    if (nums.size() >= 2) v.minor = nums[1];
    if (nums.size() >= 3) v.patch = nums[2];
    return v;
  }

  bool operator>(const SemVer& o) const {
    if (major != o.major) return major > o.major;
    if (minor != o.minor) return minor > o.minor;
    return patch > o.patch;
  }
};

struct ReleaseInfo {
  bool ok = false;
  bool update_available = false;
  std::string current_version = CLIENIX_APP_VERSION;
  std::string latest_version = CLIENIX_APP_VERSION;
  std::string release_notes = "";
  std::string error = "";
  // Internal only - strictly never serialized to any UI JSON response
  std::string internal_installer_url = "";
  int64_t asset_size = 0;
};

inline std::string resolve_hidden_repo_slug() {
#ifdef CLIENIX_REPO_HEX
  std::string decoded = crypto::xor_decode_hex(CLIENIX_REPO_HEX, 0x5A);
  if (decoded.find('/') != std::string::npos) return decoded;
#endif
  return "";
}

inline ReleaseInfo parse_github_release_json(const std::string& json_body,
                                             const std::string& current_ver = CLIENIX_APP_VERSION) {
  ReleaseInfo info;
  info.current_version = current_ver;
  bool ok = false;
  JsonValue root = JsonValue::parse(json_body, &ok);
  if (!ok || !root.is_object()) {
    info.error = "تعذر قراءة بيانات التحديث من الخادم.";
    return info;
  }

  std::string tag = root.get("tag_name").as_string();
  if (tag.empty()) {
    info.error = "لا توجد إصدارات منشورة حاليًا.";
    return info;
  }

  std::string clean_latest = (!tag.empty() && (tag[0] == 'v' || tag[0] == 'V')) ? tag.substr(1) : tag;
  info.latest_version = clean_latest;
  info.release_notes = root.get("body").as_string();

  std::string chosen_url;
  int64_t chosen_size = 0;
  for (const auto& asset : root.get("assets").as_array()) {
    std::string name = asset.get("name").as_string();
    std::string lower = name;
    for (char& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (lower.size() >= 4 && lower.substr(lower.size() - 4) == ".exe") {
      std::string dl = asset.get("browser_download_url").as_string();
      if (lower.find("setup") != std::string::npos) {
        chosen_url = dl;
        chosen_size = asset.get("size").as_int(0);
        break;
      }
      if (chosen_url.empty()) {
        chosen_url = dl;
        chosen_size = asset.get("size").as_int(0);
      }
    }
  }

  info.internal_installer_url = chosen_url;
  info.asset_size = chosen_size;
  info.ok = true;
  info.update_available = SemVer::parse(clean_latest) > SemVer::parse(current_ver) && !chosen_url.empty();
  return info;
}

inline JsonValue release_info_to_safe_ui_json(const ReleaseInfo& info) {
  // Strictly omit repository slug, URL, download location, and hostnames.
  JsonValue obj = JsonValue::object();
  obj["ok"] = info.ok;
  obj["update_available"] = info.update_available;
  obj["current_version"] = info.current_version;
  obj["latest_version"] = info.latest_version;
  obj["release_notes"] = info.release_notes;
  obj["size_bytes"] = info.asset_size;
  obj["error"] = info.error;
  return obj;
}

#ifdef _WIN32
struct HttpResponse {
  int status_code = 0;
  std::string body;
  std::string error;
};

inline HttpResponse winhttp_get(const std::wstring& full_url,
                                const std::wstring& out_file_path = L"") {
  HttpResponse res;
  URL_COMPONENTS uc{};
  uc.dwStructSize = sizeof(uc);
  wchar_t host[256]{};
  wchar_t path[2048]{};
  uc.lpszHostName = host;
  uc.dwHostNameLength = 256;
  uc.lpszUrlPath = path;
  uc.dwUrlPathLength = 2048;

  if (!WinHttpCrackUrl(full_url.c_str(), static_cast<DWORD>(full_url.size()), 0, &uc)) {
    res.error = "تعذر تجهيز اتصال التحديث.";
    return res;
  }

  HINTERNET hSession = WinHttpOpen(L"CLIENIX-Updater/1.0",
                                   WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                   WINHTTP_NO_PROXY_NAME,
                                   WINHTTP_NO_PROXY_BYPASS, 0);
  if (!hSession) {
    res.error = "تعذر فتح جلسة الشبكة.";
    return res;
  }

  WinHttpSetTimeouts(hSession, 8000, 10000, 15000, 60000);
  DWORD redirect_policy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
  WinHttpSetOption(hSession, WINHTTP_OPTION_REDIRECT_POLICY, &redirect_policy, sizeof(redirect_policy));

  HINTERNET hConnect = WinHttpConnect(hSession, host, uc.nPort, 0);
  if (!hConnect) {
    WinHttpCloseHandle(hSession);
    res.error = "تعذر الاتصال بخدمة التحديث.";
    return res;
  }

  DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
  HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"GET", path, nullptr,
                                          WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
  if (!hRequest) {
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    res.error = "تعذر إنشاء طلب التحديث.";
    return res;
  }

  WinHttpAddRequestHeaders(hRequest, L"Accept: application/vnd.github+json\r\nUser-Agent: CLIENIX-App\r\n",
                           static_cast<DWORD>(-1), WINHTTP_ADDREQ_FLAG_ADD);

  if (!WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
      !WinHttpReceiveResponse(hRequest, nullptr)) {
    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    res.error = "لا يوجد اتصال بالإنترنت أو تعذر الوصول لخادم التحديث.";
    return res;
  }

  DWORD status = 0;
  DWORD status_size = sizeof(status);
  WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                      WINHTTP_HEADER_NAME_BY_INDEX, &status, &status_size, WINHTTP_NO_HEADER_INDEX);
  res.status_code = static_cast<int>(status);

  std::ofstream file_out;
  if (!out_file_path.empty()) {
    file_out.open(std::filesystem::path(out_file_path), std::ios::binary | std::ios::trunc);
    if (!file_out) {
      WinHttpCloseHandle(hRequest);
      WinHttpCloseHandle(hConnect);
      WinHttpCloseHandle(hSession);
      res.error = "تعذر إنشاء ملف التحديث المؤقت.";
      return res;
    }
  }

  DWORD avail = 0;
  char chunk[16384];
  while (WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
    DWORD to_read = (avail > sizeof(chunk)) ? static_cast<DWORD>(sizeof(chunk)) : avail;
    DWORD read = 0;
    if (!WinHttpReadData(hRequest, chunk, to_read, &read) || read == 0) break;
    if (file_out.is_open()) {
      file_out.write(chunk, static_cast<std::streamsize>(read));
    } else {
      res.body.append(chunk, read);
    }
  }

  WinHttpCloseHandle(hRequest);
  WinHttpCloseHandle(hConnect);
  WinHttpCloseHandle(hSession);
  return res;
}

inline ReleaseInfo check_online_release() {
  std::string repo = resolve_hidden_repo_slug();
  if (repo.empty()) {
    ReleaseInfo r;
    r.ok = true;
    r.update_available = false;
    r.current_version = CLIENIX_APP_VERSION;
    r.latest_version = CLIENIX_APP_VERSION;
    return r;
  }

  std::string endpoint = "https://api.github.com/repos/" + repo + "/releases/latest";
  std::wstring wurl(endpoint.begin(), endpoint.end());
  auto http = winhttp_get(wurl);
  if (!http.error.empty()) {
    ReleaseInfo r;
    r.current_version = CLIENIX_APP_VERSION;
    r.error = http.error;
    return r;
  }
  if (http.status_code == 404) {
    ReleaseInfo r;
    r.ok = true;
    r.update_available = false;
    r.current_version = CLIENIX_APP_VERSION;
    r.latest_version = CLIENIX_APP_VERSION;
    return r;
  }
  if (http.status_code != 200) {
    ReleaseInfo r;
    r.current_version = CLIENIX_APP_VERSION;
    r.error = "خدمة التحديث غير متاحة حاليًا.";
    return r;
  }
  return parse_github_release_json(http.body, CLIENIX_APP_VERSION);
}

inline bool download_and_run_silent_installer(const std::string& install_dir,
                                              std::string& out_error) {
  ReleaseInfo info = check_online_release();
  if (!info.update_available || info.internal_installer_url.empty()) {
    out_error = info.error.empty() ? "أنت تستخدم أحدث إصدار بالفعل." : info.error;
    return false;
  }

  wchar_t temp_dir[MAX_PATH]{};
  GetTempPathW(MAX_PATH, temp_dir);
  std::wstring setup_path = std::wstring(temp_dir) + L"CLIENIX_Setup_Update.exe";

  std::wstring wdl(info.internal_installer_url.begin(), info.internal_installer_url.end());
  auto dl = winhttp_get(wdl, setup_path);
  if (!dl.error.empty() || dl.status_code != 200) {
    out_error = "تعذر تنزيل التحديث الجديد. حاول مرة أخرى لاحقًا.";
    return false;
  }

  // Basic Windows PE header check ("MZ")
  {
    std::ifstream chk(std::filesystem::path(setup_path), std::ios::binary);
    char magic[2]{};
    chk.read(magic, 2);
    if (magic[0] != 'M' || magic[1] != 'Z') {
      out_error = "ملف التحديث غير صالح.";
      return false;
    }
  }

  std::wstring wdir;
  int len = MultiByteToWideChar(CP_UTF8, 0, install_dir.c_str(), -1, nullptr, 0);
  if (len > 0) {
    wdir.resize(static_cast<size_t>(len - 1));
    MultiByteToWideChar(CP_UTF8, 0, install_dir.c_str(), -1, wdir.data(), len);
  }

  std::wstring params = L"/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /CLOSEAPPLICATIONS /RESTARTAPPLICATIONS /RELAUNCH=1";
  if (!wdir.empty()) {
    params += L" /DIR=\"" + wdir + L"\"";
  }

  HINSTANCE rc = ShellExecuteW(nullptr, L"open", setup_path.c_str(), params.c_str(), nullptr, SW_SHOWNORMAL);
  if (reinterpret_cast<INT_PTR>(rc) <= 32) {
    out_error = "تعذر بدء تثبيت التحديث الجديد.";
    return false;
  }
  return true;
}
#else
inline ReleaseInfo check_online_release() {
  ReleaseInfo r;
  r.ok = true;
  r.current_version = CLIENIX_APP_VERSION;
  r.latest_version = CLIENIX_APP_VERSION;
  return r;
}

inline bool download_and_run_silent_installer(const std::string&, std::string& out_error) {
  out_error = "التحديث التلقائي متاح على نظام ويندوز.";
  return false;
}
#endif

} // namespace clienix::updater
