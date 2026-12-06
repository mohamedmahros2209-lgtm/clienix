#pragma once

#include "crypto.hpp"
#include "json.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>

#ifndef CLIENIX_LICENSING_ENABLED
#define CLIENIX_LICENSING_ENABLED 0
#endif

namespace clienix::licensing {

inline std::string signing_secret() {
  // Secret used strictly when paid licensing is turned on via CLIENIX_LICENSING_ENABLED=1.
  return crypto::sha256_hex("CLIENIX_PRO_LICENSE_MASTER_2026_V1");
}

inline bool is_licensing_enabled() {
  return CLIENIX_LICENSING_ENABLED != 0;
}

struct LicenseValidationResult {
  bool enabled = false;
  bool valid = true;
  bool free_mode = true;
  std::string tier = "FREE";
  std::string expires_at = "";
  std::string masked_key = "";
  std::string error = "";
};

inline std::string current_ymd() {
  std::time_t now = std::time(nullptr);
  std::tm tm_val{};
#ifdef _WIN32
  localtime_s(&tm_val, &now);
#else
  localtime_r(&now, &tm_val);
#endif
  char buf[48];
  std::snprintf(buf, sizeof(buf), "%04d%02d%02d", tm_val.tm_year + 1900, tm_val.tm_mon + 1, tm_val.tm_mday);
  return std::string(buf);
}

inline std::string generate_signed_key(const std::string& tier,
                                       const std::string& yyyymmdd,
                                       const std::string& hwid_or_any = "ANY") {
  std::string t = tier.empty() ? "PRO" : tier;
  for (char& c : t) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  std::string exp = yyyymmdd.empty() ? "20991231" : yyyymmdd;
  std::string payload = t + "-" + exp + "-" + hwid_or_any;
  std::string mac = crypto::hmac_sha256_hex(signing_secret(), payload);
  std::string sig = mac.substr(0, 12);
  for (char& c : sig) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return "CLX-" + t + "-" + exp + "-" + sig;
}

inline bool verify_license_key(const std::string& raw_key,
                               const std::string& machine_hwid,
                               std::string& out_tier,
                               std::string& out_expiry,
                               std::string& out_error,
                               const std::string& today_override = "") {
  std::string key;
  for (char c : raw_key) {
    if (!std::isspace(static_cast<unsigned char>(c))) {
      key.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    }
  }
  if (key.rfind("CLX-", 0) != 0) {
    out_error = "صيغة مفتاح التفعيل غير صالحة.";
    return false;
  }
  // Format: CLX-<TIER>-<YYYYMMDD>-<12HEX>
  std::vector<std::string> parts;
  size_t start = 0;
  while (start <= key.size()) {
    size_t dash = key.find('-', start);
    if (dash == std::string::npos) {
      parts.push_back(key.substr(start));
      break;
    }
    parts.push_back(key.substr(start, dash - start));
    start = dash + 1;
  }
  if (parts.size() != 4 || parts[0] != "CLX" || parts[2].size() != 8 || parts[3].size() != 12) {
    out_error = "مفتاح التفعيل غير مكتمل.";
    return false;
  }

  const std::string& tier = parts[1];
  const std::string& expiry = parts[2];
  const std::string& sig = parts[3];

  for (char c : expiry) {
    if (!std::isdigit(static_cast<unsigned char>(c))) {
      out_error = "تاريخ انتهاء الترخيص غير صالح.";
      return false;
    }
  }

  std::string today = today_override.empty() ? current_ymd() : today_override;
  if (expiry < today) {
    out_error = "انتهت صلاحية هذا الترخيص.";
    return false;
  }

  auto check_target = [&](const std::string& target) -> bool {
    std::string expected = crypto::hmac_sha256_hex(signing_secret(), tier + "-" + expiry + "-" + target).substr(0, 12);
    for (char& c : expected) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return crypto::constant_time_equal(sig, expected);
  };

  if (!check_target(machine_hwid) && !check_target("ANY")) {
    out_error = "مفتاح التفعيل غير صالح أو مخصص لجهاز آخر.";
    return false;
  }

  out_tier = tier;
  out_expiry = expiry.substr(0, 4) + "-" + expiry.substr(4, 2) + "-" + expiry.substr(6, 2);
  out_error.clear();
  return true;
}

inline std::string get_license_file_path(const std::string& custom_dir = "") {
  if (!custom_dir.empty()) {
    return (std::filesystem::path(custom_dir) / "license.dat").string();
  }
#ifdef _WIN32
  const char* local_app = std::getenv("LOCALAPPDATA");
  if (local_app && *local_app) {
    return (std::filesystem::path(local_app) / "CLIENIX" / "license.dat").string();
  }
#endif
  return "license.dat";
}

inline LicenseValidationResult evaluate_license(const std::string& license_path_override = "",
                                                bool force_enabled_for_test = false,
                                                const std::string& today_override = "") {
  LicenseValidationResult res;
  const bool active = force_enabled_for_test || is_licensing_enabled();
  res.enabled = active;

  // Currently disabled by default -> 100% free unrestricted usage, zero UI prompt.
  if (!active) {
    res.valid = true;
    res.free_mode = true;
    res.tier = "FREE";
    return res;
  }

  res.free_mode = false;
  res.valid = false;
  std::string path = license_path_override.empty() ? get_license_file_path() : license_path_override;
  if (!std::filesystem::exists(path)) {
    res.error = "البرنامج يتطلب مفتاح تفعيل صالح للاستمرار.";
    return res;
  }

  std::ifstream in(path);
  std::string raw((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  std::string key = crypto::dpapi_unprotect(raw);
  if (key.empty()) key = raw;

  std::string tier, exp, err;
  if (verify_license_key(key, crypto::get_machine_hwid(), tier, exp, err, today_override)) {
    res.valid = true;
    res.tier = tier;
    res.expires_at = exp;
    res.masked_key = key.size() > 8 ? ("CLX-****-" + key.substr(key.size() - 6)) : "****";
  } else {
    res.error = err;
  }
  return res;
}

inline bool save_license_key(const std::string& raw_key,
                             std::string& out_error,
                             const std::string& license_path_override = "") {
  std::string tier, exp;
  if (!verify_license_key(raw_key, crypto::get_machine_hwid(), tier, exp, out_error)) {
    return false;
  }
  std::string path = license_path_override.empty() ? get_license_file_path() : license_path_override;
  std::filesystem::path p(path);
  if (p.has_parent_path()) {
    std::filesystem::create_directories(p.parent_path());
  }
  std::ofstream out(path, std::ios::trunc);
  if (!out) {
    out_error = "تعذر حفظ ملف الترخيص على الجهاز.";
    return false;
  }
  out << crypto::dpapi_protect(raw_key);
  return true;
}

inline JsonValue license_status_json(const std::string& license_path_override = "") {
  auto st = evaluate_license(license_path_override);
  JsonValue obj = JsonValue::object();
  obj["enabled"] = st.enabled;
  obj["valid"] = st.valid;
  obj["free_mode"] = st.free_mode;
  obj["tier"] = st.tier;
  obj["expires_at"] = st.expires_at;
  obj["masked_key"] = st.masked_key;
  obj["hwid"] = st.enabled ? crypto::get_machine_hwid() : "";
  obj["error"] = st.error;
  return obj;
}

} // namespace clienix::licensing
