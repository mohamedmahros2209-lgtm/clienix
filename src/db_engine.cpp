#include "db_engine.hpp"
#include "crypto.hpp"
#include "license.hpp"
#include "sql_compat.hpp"
#include "xlsx_compat.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

#ifdef CLIENIX_HAS_SQLITE
#include <sqlite3.h>
#endif

#ifdef CLIENIX_HAS_LIBPQ
#include <libpq-fe.h>
#endif

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace clienix::db {

namespace fs = std::filesystem;

namespace {

std::string now_iso() {
  std::time_t t = std::time(nullptr);
  std::tm tm_val{};
#ifdef _WIN32
  localtime_s(&tm_val, &t);
#else
  localtime_r(&t, &tm_val);
#endif
  char buf[32];
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d",
                tm_val.tm_year + 1900, tm_val.tm_mon + 1, tm_val.tm_mday,
                tm_val.tm_hour, tm_val.tm_min, tm_val.tm_sec);
  return std::string(buf);
}

int64_t epoch_seconds() {
  return std::chrono::duration_cast<std::chrono::seconds>(
    std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string get_computer_name_utf8() {
#ifdef _WIN32
  char buf[256]{};
  DWORD sz = sizeof(buf);
  if (GetComputerNameA(buf, &sz)) return std::string(buf);
#endif
  return "WORKSTATION";
}

std::string to_lower_ascii(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

std::string trim_str(const std::string& s) {
  size_t a = 0;
  while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
  size_t b = s.size();
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
  return s.substr(a, b - a);
}

// UTF-8 <-> filesystem path helpers (std::filesystem narrow strings use the ANSI code page on Windows,
// which corrupts Arabic file/folder names, so every UTF-8 string is converted explicitly).
fs::path u8p(const std::string& s) {
#ifdef _WIN32
  if (s.empty()) return fs::path();
  int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
  if (len <= 1) return fs::path();
  std::wstring w(static_cast<size_t>(len - 1), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), len);
  return fs::path(w);
#else
  return fs::path(s);
#endif
}

std::string p8(const fs::path& p) {
#ifdef _WIN32
  std::wstring w = p.wstring();
  if (w.empty()) return std::string();
  int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
  if (len <= 1) return std::string();
  std::string out(static_cast<size_t>(len - 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, out.data(), len, nullptr, nullptr);
  return out;
#else
  return p.string();
#endif
}

std::string read_text_file(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  if (!in) return "";
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

bool write_text_file_atomic(const fs::path& p, const std::string& text) {
  try {
    if (p.has_parent_path()) fs::create_directories(p.parent_path());
    fs::path tmp = p;
    tmp += ".tmp";
    {
      std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
      if (!out) return false;
      out.write(text.data(), static_cast<std::streamsize>(text.size()));
    }
    std::error_code ec;
    fs::rename(tmp, p, ec);
    if (ec) {
      fs::remove(p, ec);
      fs::rename(tmp, p, ec);
    }
    return !ec;
  } catch (...) {
    return false;
  }
}

std::string read_text_file(const std::string& p) { return read_text_file(u8p(p)); }
bool write_text_file_atomic(const std::string& p, const std::string& text) { return write_text_file_atomic(u8p(p), text); }

fs::path local_appdata_clienix_dir() {
#ifdef _WIN32
  const wchar_t* local_app = _wgetenv(L"LOCALAPPDATA");
  if (local_app && *local_app) {
    return fs::path(local_app) / L"CLIENIX";
  }
#endif
  return fs::path();
}

bool is_dir_writable(const fs::path& dir) {
  std::error_code ec;
  if (dir.empty()) return false;
  fs::create_directories(dir, ec);
  if (ec) return false;
  fs::path probe = dir / ".clienix_write_test.tmp";
  {
    std::ofstream out(probe, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out << "1";
    if (!out.good()) return false;
  }
  fs::remove(probe, ec);
  return true;
}

std::string role_label_ar(const std::string& role) {
  if (role == "admin") return "مدير عام";
  if (role == "manager") return "مدير";
  return "مستخدم";
}

JsonValue make_error(const std::string& msg) {
  JsonValue obj = JsonValue::object();
  obj["ok"] = false;
  obj["error"] = msg;
  return obj;
}

JsonValue make_ok(const JsonValue& extra = JsonValue::object()) {
  JsonValue obj = extra.is_object() ? extra : JsonValue::object();
  obj["ok"] = true;
  return obj;
}

std::string build_pg_conninfo(const PgConfig& cfg) {
  auto esc = [](const std::string& v) {
    std::string out = "'";
    for (char c : v) {
      if (c == '\\' || c == '\'') out.push_back('\\');
      out.push_back(c);
    }
    out.push_back('\'');
    return out;
  };
  return "host=" + esc(cfg.host) +
         " port=" + std::to_string(cfg.port > 0 ? cfg.port : 5432) +
         " dbname=" + esc(cfg.dbname.empty() ? "clienix" : cfg.dbname) +
         " user=" + esc(cfg.user.empty() ? "clienix_app" : cfg.user) +
         " password=" + esc(cfg.password) +
         " sslmode=" + esc(cfg.sslmode.empty() ? "prefer" : cfg.sslmode) +
         " connect_timeout=6";
}

std::vector<std::string> split_csv_line(const std::string& line) {
  std::vector<std::string> cells;
  std::string cur;
  bool in_quotes = false;
  for (size_t i = 0; i < line.size(); ++i) {
    char c = line[i];
    if (c == '"') {
      if (in_quotes && i + 1 < line.size() && line[i + 1] == '"') {
        cur.push_back('"');
        ++i;
      } else {
        in_quotes = !in_quotes;
      }
    } else if (c == ',' && !in_quotes) {
      cells.push_back(trim_str(cur));
      cur.clear();
    } else {
      cur.push_back(c);
    }
  }
  cells.push_back(trim_str(cur));
  return cells;
}

std::string csv_escape(const std::string& v) {
  bool need = v.find_first_of(",\"\r\n") != std::string::npos;
  if (!need) return v;
  std::string out = "\"";
  for (char c : v) {
    if (c == '"') out += "\"\"";
    else out.push_back(c);
  }
  out.push_back('"');
  return out;
}

std::vector<uint8_t> read_binary_file(const fs::path& p) {
  std::ifstream in(p, std::ios::binary | std::ios::ate);
  if (!in) return {};
  auto sz = in.tellg();
  if (sz <= 0) return {};
  std::vector<uint8_t> buf(static_cast<size_t>(sz));
  in.seekg(0, std::ios::beg);
  in.read(reinterpret_cast<char*>(buf.data()), sz);
  return buf;
}

bool write_binary_file_atomic(const fs::path& p, const std::vector<uint8_t>& bytes) {
  try {
    if (p.has_parent_path()) fs::create_directories(p.parent_path());
    fs::path tmp = p;
    tmp += ".tmp";
    {
      std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
      if (!out) return false;
      out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    std::error_code ec;
    fs::rename(tmp, p, ec);
    if (ec) {
      fs::remove(p, ec);
      fs::rename(tmp, p, ec);
    }
    return !ec;
  } catch (...) {
    return false;
  }
}

bool is_valid_utf8(const std::string& s) {
  size_t i = 0;
  while (i < s.size()) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    int seq = 0;
    if (c < 0x80) seq = 1;
    else if ((c >> 5) == 0x6) seq = 2;
    else if ((c >> 4) == 0xE) seq = 3;
    else if ((c >> 3) == 0x1E) seq = 4;
    else return false;
    if (i + static_cast<size_t>(seq) > s.size()) return false;
    for (int j = 1; j < seq; ++j) {
      if ((static_cast<unsigned char>(s[i + static_cast<size_t>(j)]) >> 6) != 0x2) return false;
    }
    i += static_cast<size_t>(seq);
  }
  return true;
}

std::string ensure_utf8_text(const std::string& raw) {
  if (raw.empty() || is_valid_utf8(raw)) return raw;
#ifdef _WIN32
  int wlen = MultiByteToWideChar(1256, 0, raw.data(), static_cast<int>(raw.size()), nullptr, 0);
  if (wlen > 0) {
    std::wstring w(static_cast<size_t>(wlen), L'\0');
    MultiByteToWideChar(1256, 0, raw.data(), static_cast<int>(raw.size()), w.data(), wlen);
    int ulen = WideCharToMultiByte(CP_UTF8, 0, w.data(), wlen, nullptr, 0, nullptr, nullptr);
    if (ulen > 0) {
      std::string out(static_cast<size_t>(ulen), '\0');
      WideCharToMultiByte(CP_UTF8, 0, w.data(), wlen, out.data(), ulen, nullptr, nullptr);
      return out;
    }
  }
#endif
  return raw;
}

} // namespace

struct DbEngine::Impl {
#ifdef CLIENIX_HAS_SQLITE
  sqlite3* sqlite_conn = nullptr;
#endif
#ifdef CLIENIX_HAS_LIBPQ
  PGconn* pg_conn = nullptr;
  std::string pg_conninfo;
#endif

  void close_connections() {
#ifdef CLIENIX_HAS_SQLITE
    if (sqlite_conn) {
      sqlite3_close(sqlite_conn);
      sqlite_conn = nullptr;
    }
#endif
#ifdef CLIENIX_HAS_LIBPQ
    if (pg_conn) {
      PQfinish(pg_conn);
      pg_conn = nullptr;
    }
#endif
  }

#ifdef CLIENIX_HAS_SQLITE
  sqlite3* get_sqlite(const std::string& path, std::string* err) {
    if (sqlite_conn) return sqlite_conn;
    fs::path p = u8p(path);
    std::error_code ec;
    if (p.has_parent_path()) fs::create_directories(p.parent_path(), ec);
    if (sqlite3_open(path.c_str(), &sqlite_conn) != SQLITE_OK) {
      if (err) *err = sqlite_conn ? sqlite3_errmsg(sqlite_conn) : "Failed to open SQLite";
      close_connections();
      return nullptr;
    }
    sqlite3_busy_timeout(sqlite_conn, 5000);
    sqlite3_exec(
      sqlite_conn,
      "PRAGMA foreign_keys = ON;"
      "PRAGMA journal_mode = WAL;"
      "PRAGMA synchronous = NORMAL;"
      "PRAGMA temp_store = MEMORY;"
      "PRAGMA cache_size = -16384;"
      "PRAGMA mmap_size = 67108864;",
      nullptr, nullptr, nullptr);
    return sqlite_conn;
  }
#endif

#ifdef CLIENIX_HAS_LIBPQ
  PGconn* get_pg(const PgConfig& cfg, std::string* err) {
#ifdef _WIN32
    HMODULE pq_mod = GetModuleHandleW(L"libpq.dll");
    if (!pq_mod) pq_mod = LoadLibraryW(L"libpq.dll");
    if (!pq_mod) {
      if (err) *err = "تعذر تحميل مكتبة libpq.dll الخاصة بـ PostgreSQL. تأكد من وجود ملفات DLL بجانب البرنامج.";
      return nullptr;
    }
#endif
    std::string ci = build_pg_conninfo(cfg);
    if (pg_conn && pg_conninfo == ci && PQstatus(pg_conn) == CONNECTION_OK) {
      return pg_conn;
    }
    if (pg_conn) {
      PQfinish(pg_conn);
      pg_conn = nullptr;
    }
    pg_conn = PQconnectdb(ci.c_str());
    pg_conninfo = ci;
    if (!pg_conn || PQstatus(pg_conn) != CONNECTION_OK) {
      if (err) *err = pg_conn ? PQerrorMessage(pg_conn) : "PostgreSQL connection error";
      if (pg_conn) {
        PQfinish(pg_conn);
        pg_conn = nullptr;
      }
      return nullptr;
    }
    PQsetClientEncoding(pg_conn, "UTF8");
    return pg_conn;
  }
#endif
};

DbEngine::DbEngine() : impl_(std::make_unique<Impl>()) {}
DbEngine::~DbEngine() { shutdown(); }

void DbEngine::shutdown() {
  std::lock_guard<std::recursive_mutex> lk(mu_);
  if (impl_) impl_->close_connections();
}

std::string DbEngine::config_file_path() const {
  fs::path app_cfg = u8p(app_dir_) / "office_config.json";
  std::error_code ec;
  if (fs::exists(app_cfg, ec) || is_dir_writable(u8p(app_dir_))) {
    return p8(app_cfg);
  }
  fs::path local_dir = local_appdata_clienix_dir();
  if (!local_dir.empty()) return p8(local_dir / "office_config.json");
  return p8(app_cfg);
}

std::string DbEngine::ui_prefs_file_path() const {
  fs::path app_prefs = u8p(app_dir_) / "ui_prefs.json";
  std::error_code ec;
  if (fs::exists(app_prefs, ec) || is_dir_writable(u8p(app_dir_))) {
    return p8(app_prefs);
  }
  fs::path local_dir = local_appdata_clienix_dir();
  if (!local_dir.empty()) return p8(local_dir / "ui_prefs.json");
  return p8(app_prefs);
}

std::string DbEngine::login_prefs_file_path() const {
  fs::path local_dir = local_appdata_clienix_dir();
  if (!local_dir.empty()) {
    return p8(local_dir / "login_prefs.json");
  }
  return p8(u8p(app_dir_) / "login_prefs.json");
}

void DbEngine::load_office_config() {
  backend_ = "sqlite";
  data_dir_ = app_dir_;
  pg_cfg_ = PgConfig{};
  auto_backup_cfg_ = AutoBackupConfig{};

  std::string raw = read_text_file(config_file_path());
  bool has_custom_data_dir = false;
  if (!raw.empty()) {
    bool ok = false;
    JsonValue cfg = JsonValue::parse(raw, &ok);
    if (ok && cfg.is_object()) {
      std::string dd = trim_str(cfg.get("data_dir").as_string());
      if (!dd.empty()) {
        data_dir_ = dd;
        has_custom_data_dir = true;
      }
      std::string bk = to_lower_ascii(trim_str(cfg.get("db_backend").as_string()));
      if (bk == "postgres" || bk == "postgresql" || bk == "pg") {
        backend_ = "postgres";
      }
      const JsonValue& pg = cfg.get("postgres");
      if (pg.is_object()) {
        if (!pg.get("host").as_string().empty()) pg_cfg_.host = pg.get("host").as_string();
        if (pg.get("port").as_int(0) > 0) pg_cfg_.port = static_cast<int>(pg.get("port").as_int(5432));
        if (!pg.get("dbname").as_string().empty()) pg_cfg_.dbname = pg.get("dbname").as_string();
        if (!pg.get("user").as_string().empty()) pg_cfg_.user = pg.get("user").as_string();
        if (!pg.get("sslmode").as_string().empty()) pg_cfg_.sslmode = pg.get("sslmode").as_string();
        std::string enc = pg.get("password_enc").as_string();
        if (!enc.empty()) pg_cfg_.password = crypto::dpapi_unprotect(enc);
        else if (!pg.get("password").as_string().empty()) pg_cfg_.password = pg.get("password").as_string();
      }
      const JsonValue& ab = cfg.get("auto_backup");
      if (ab.is_object()) {
        auto_backup_cfg_.enabled = ab.get("enabled").as_bool(false);
        int iv = static_cast<int>(ab.get("interval_days").as_int(7));
        auto_backup_cfg_.interval_days = (iv >= 1) ? iv : 7;
        auto_backup_cfg_.folder = trim_str(ab.get("folder").as_string());
        auto_backup_cfg_.last_backup_ts = ab.get("last_backup_ts").as_int(0);
        auto_backup_cfg_.last_backup_at = ab.get("last_backup_at").as_string();
        auto_backup_cfg_.last_backup_file = ab.get("last_backup_file").as_string();
      }
    }
  }

  std::error_code ec;
  if (!has_custom_data_dir && !fs::exists(u8p(app_dir_) / "archive.db", ec) && !is_dir_writable(u8p(app_dir_))) {
    fs::path local_dir = local_appdata_clienix_dir();
    if (!local_dir.empty()) {
      data_dir_ = p8(local_dir / "Data");
    }
  }

  db_path_ = p8(u8p(data_dir_) / "archive.db");
  archive_dir_ = p8(u8p(data_dir_) / "Archive");
  fs::create_directories(u8p(archive_dir_), ec);
}

bool DbEngine::save_office_config() const {
  JsonValue pg = JsonValue::object();
  pg["host"] = pg_cfg_.host;
  pg["port"] = static_cast<int64_t>(pg_cfg_.port);
  pg["dbname"] = pg_cfg_.dbname;
  pg["user"] = pg_cfg_.user;
  pg["sslmode"] = pg_cfg_.sslmode;
  pg["password_enc"] = crypto::dpapi_protect(pg_cfg_.password);

  JsonValue ab = JsonValue::object();
  ab["enabled"] = auto_backup_cfg_.enabled;
  ab["interval_days"] = static_cast<int64_t>(auto_backup_cfg_.interval_days);
  ab["folder"] = auto_backup_cfg_.folder;
  ab["last_backup_ts"] = auto_backup_cfg_.last_backup_ts;
  ab["last_backup_at"] = auto_backup_cfg_.last_backup_at;
  ab["last_backup_file"] = auto_backup_cfg_.last_backup_file;

  JsonValue root = JsonValue::object();
  root["db_backend"] = backend_;
  root["data_dir"] = (data_dir_ == app_dir_) ? "" : data_dir_;
  root["postgres"] = pg;
  root["auto_backup"] = ab;
  return write_text_file_atomic(config_file_path(), root.dump(2));
}

bool DbEngine::exec_sql(const std::string& sql, const std::vector<DbParam>& params, std::string* err) {
  std::lock_guard<std::recursive_mutex> lk(mu_);
  if (is_pg()) {
#ifdef CLIENIX_HAS_LIBPQ
    PGconn* conn = impl_->get_pg(pg_cfg_, err);
    if (!conn) return false;
    std::string pg_sql = sql_compat::translate_sql_to_postgres(sql);
    std::vector<std::string> holder;
    std::vector<const char*> values;
    holder.reserve(params.size());
    values.reserve(params.size());
    for (const auto& p : params) {
      if (p.kind == DbParam::Kind::Null) {
        values.push_back(nullptr);
      } else if (p.kind == DbParam::Kind::Int) {
        holder.push_back(std::to_string(p.int_val));
        values.push_back(holder.back().c_str());
      } else if (p.kind == DbParam::Kind::Double) {
        holder.push_back(std::to_string(p.double_val));
        values.push_back(holder.back().c_str());
      } else {
        values.push_back(p.text_val.c_str());
      }
    }
    PGresult* res = PQexecParams(conn, pg_sql.c_str(), static_cast<int>(values.size()),
                                 nullptr, values.empty() ? nullptr : values.data(),
                                 nullptr, nullptr, 0);
    ExecStatusType st = PQresultStatus(res);
    bool ok = (st == PGRES_COMMAND_OK || st == PGRES_TUPLES_OK);
    if (!ok && err) *err = PQresultErrorMessage(res);
    PQclear(res);
    return ok;
#else
    if (err) *err = "دعم PostgreSQL غير مدمج في هذه النسخة.";
    return false;
#endif
  } else {
#ifdef CLIENIX_HAS_SQLITE
    sqlite3* db = impl_->get_sqlite(db_path_, err);
    if (!db) return false;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
      if (err) *err = sqlite3_errmsg(db);
      return false;
    }
    for (int i = 0; i < static_cast<int>(params.size()); ++i) {
      const auto& p = params[i];
      if (p.kind == DbParam::Kind::Null) sqlite3_bind_null(stmt, i + 1);
      else if (p.kind == DbParam::Kind::Int) sqlite3_bind_int64(stmt, i + 1, p.int_val);
      else if (p.kind == DbParam::Kind::Double) sqlite3_bind_double(stmt, i + 1, p.double_val);
      else sqlite3_bind_text(stmt, i + 1, p.text_val.c_str(), static_cast<int>(p.text_val.size()), SQLITE_TRANSIENT);
    }
    int rc = sqlite3_step(stmt);
    bool ok = (rc == SQLITE_DONE || rc == SQLITE_ROW);
    if (!ok && err) *err = sqlite3_errmsg(db);
    sqlite3_finalize(stmt);
    return ok;
#else
    if (err) *err = "دعم SQLite غير مدمج.";
    return false;
#endif
  }
}

int64_t DbEngine::insert_returning_id(const std::string& sql, const std::vector<DbParam>& params, std::string* err) {
  std::lock_guard<std::recursive_mutex> lk(mu_);
  if (is_pg()) {
    std::string with_ret = sql;
    std::string lower = to_lower_ascii(with_ret);
    if (lower.find("returning") == std::string::npos) {
      with_ret += " RETURNING id";
    }
    auto rows = query_rows(with_ret, params, err);
    if (!rows.empty()) {
      auto it = rows[0].find("id");
      if (it != rows[0].end()) return it->second.as_int(0);
    }
    return 0;
  } else {
    if (!exec_sql(sql, params, err)) return 0;
#ifdef CLIENIX_HAS_SQLITE
    sqlite3* db = impl_->get_sqlite(db_path_, err);
    return db ? static_cast<int64_t>(sqlite3_last_insert_rowid(db)) : 0;
#else
    return 0;
#endif
  }
}

DbRows DbEngine::query_rows(const std::string& sql, const std::vector<DbParam>& params, std::string* err) {
  std::lock_guard<std::recursive_mutex> lk(mu_);
  DbRows out;
  if (is_pg()) {
#ifdef CLIENIX_HAS_LIBPQ
    PGconn* conn = impl_->get_pg(pg_cfg_, err);
    if (!conn) return out;
    std::string pg_sql = sql_compat::translate_sql_to_postgres(sql);
    std::vector<std::string> holder;
    std::vector<const char*> values;
    holder.reserve(params.size());
    values.reserve(params.size());
    for (const auto& p : params) {
      if (p.kind == DbParam::Kind::Null) {
        values.push_back(nullptr);
      } else if (p.kind == DbParam::Kind::Int) {
        holder.push_back(std::to_string(p.int_val));
        values.push_back(holder.back().c_str());
      } else if (p.kind == DbParam::Kind::Double) {
        holder.push_back(std::to_string(p.double_val));
        values.push_back(holder.back().c_str());
      } else {
        values.push_back(p.text_val.c_str());
      }
    }
    PGresult* res = PQexecParams(conn, pg_sql.c_str(), static_cast<int>(values.size()),
                                 nullptr, values.empty() ? nullptr : values.data(),
                                 nullptr, nullptr, 0);
    if (PQresultStatus(res) != PGRES_TUPLES_OK) {
      if (err) *err = PQresultErrorMessage(res);
      PQclear(res);
      return out;
    }
    int n_rows = PQntuples(res);
    int n_cols = PQnfields(res);
    for (int r = 0; r < n_rows; ++r) {
      DbRow row;
      for (int c = 0; c < n_cols; ++c) {
        std::string col = PQfname(res, c);
        if (PQgetisnull(res, r, c)) {
          row[col] = JsonValue(nullptr);
        } else {
          Oid oid = PQftype(res, c);
          std::string val(PQgetvalue(res, r, c));
          if (oid == 20 || oid == 21 || oid == 23) {
            try { row[col] = JsonValue(static_cast<int64_t>(std::stoll(val))); }
            catch (...) { row[col] = JsonValue(val); }
          } else if (oid == 700 || oid == 701) {
            try { row[col] = JsonValue(std::stod(val)); }
            catch (...) { row[col] = JsonValue(val); }
          } else {
            row[col] = JsonValue(val);
          }
        }
      }
      out.push_back(std::move(row));
    }
    PQclear(res);
#endif
  } else {
#ifdef CLIENIX_HAS_SQLITE
    sqlite3* db = impl_->get_sqlite(db_path_, err);
    if (!db) return out;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
      if (err) *err = sqlite3_errmsg(db);
      return out;
    }
    for (int i = 0; i < static_cast<int>(params.size()); ++i) {
      const auto& p = params[i];
      if (p.kind == DbParam::Kind::Null) sqlite3_bind_null(stmt, i + 1);
      else if (p.kind == DbParam::Kind::Int) sqlite3_bind_int64(stmt, i + 1, p.int_val);
      else if (p.kind == DbParam::Kind::Double) sqlite3_bind_double(stmt, i + 1, p.double_val);
      else sqlite3_bind_text(stmt, i + 1, p.text_val.c_str(), static_cast<int>(p.text_val.size()), SQLITE_TRANSIENT);
    }
    int n_cols = sqlite3_column_count(stmt);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
      DbRow row;
      for (int c = 0; c < n_cols; ++c) {
        std::string col = sqlite3_column_name(stmt, c);
        int t = sqlite3_column_type(stmt, c);
        if (t == SQLITE_NULL) row[col] = JsonValue(nullptr);
        else if (t == SQLITE_INTEGER) row[col] = JsonValue(static_cast<int64_t>(sqlite3_column_int64(stmt, c)));
        else if (t == SQLITE_FLOAT) row[col] = JsonValue(sqlite3_column_double(stmt, c));
        else {
          const unsigned char* txt = sqlite3_column_text(stmt, c);
          int sz = sqlite3_column_bytes(stmt, c);
          row[col] = JsonValue(std::string(reinterpret_cast<const char*>(txt), static_cast<size_t>(sz)));
        }
      }
      out.push_back(std::move(row));
    }
    sqlite3_finalize(stmt);
#endif
  }
  return out;
}

bool DbEngine::ensure_schema(std::string& err_out) {
  if (is_pg()) {
    exec_sql("SELECT pg_advisory_lock(72109481)");
  }
  for (const auto& stmt : sql_compat::sqlite_schema_statements()) {
    if (!exec_sql(stmt, {}, &err_out)) {
      if (is_pg()) exec_sql("SELECT pg_advisory_unlock(72109481)");
      return false;
    }
  }
  // Lightweight migrations for existing databases BEFORE post-migration indexes
  if (is_pg()) {
    const char* pg_migs[] = {
      "ALTER TABLE users ADD COLUMN IF NOT EXISTS can_view_phone INTEGER NOT NULL DEFAULT 1",
      "ALTER TABLE users ADD COLUMN IF NOT EXISTS can_view_national_id INTEGER NOT NULL DEFAULT 1",
      "ALTER TABLE users ADD COLUMN IF NOT EXISTS can_view_tax_number INTEGER NOT NULL DEFAULT 1",
      "ALTER TABLE users ADD COLUMN IF NOT EXISTS can_view_commercial_register INTEGER NOT NULL DEFAULT 1",
      "ALTER TABLE users ADD COLUMN IF NOT EXISTS can_view_address INTEGER NOT NULL DEFAULT 1",
      "ALTER TABLE users ADD COLUMN IF NOT EXISTS can_view_tax_office INTEGER NOT NULL DEFAULT 1",
      "ALTER TABLE users ADD COLUMN IF NOT EXISTS can_view_portals INTEGER NOT NULL DEFAULT 1",
      "ALTER TABLE users ADD COLUMN IF NOT EXISTS can_view_reports INTEGER NOT NULL DEFAULT 1",
      "ALTER TABLE users ADD COLUMN IF NOT EXISTS email TEXT NOT NULL DEFAULT ''",
      "ALTER TABLE clients ADD COLUMN IF NOT EXISTS address TEXT NOT NULL DEFAULT ''",
      "ALTER TABLE clients ADD COLUMN IF NOT EXISTS national_id TEXT NOT NULL DEFAULT ''",
      "ALTER TABLE clients ADD COLUMN IF NOT EXISTS tax_office TEXT NOT NULL DEFAULT ''",
      "ALTER TABLE clients ADD COLUMN IF NOT EXISTS legal_entity TEXT NOT NULL DEFAULT ''",
      "ALTER TABLE clients ADD COLUMN IF NOT EXISTS whatsapp_number TEXT NOT NULL DEFAULT ''",
      "ALTER TABLE clients ADD COLUMN IF NOT EXISTS contact_email TEXT NOT NULL DEFAULT ''",
      "ALTER TABLE clients ALTER COLUMN commercial_register SET DEFAULT ''",
      "ALTER TABLE documents ADD COLUMN IF NOT EXISTS doc_date TEXT NOT NULL DEFAULT ''",
      "ALTER TABLE documents ADD COLUMN IF NOT EXISTS is_deleted INTEGER NOT NULL DEFAULT 0",
      "ALTER TABLE documents ADD COLUMN IF NOT EXISTS deleted_at TEXT NOT NULL DEFAULT ''",
      "ALTER TABLE documents ADD COLUMN IF NOT EXISTS deleted_ts BIGINT NOT NULL DEFAULT 0",
      "ALTER TABLE documents ADD COLUMN IF NOT EXISTS deleted_by TEXT NOT NULL DEFAULT ''",
      "ALTER TABLE clients DROP CONSTRAINT IF EXISTS clients_file_number_file_sub_key",
      "ALTER TABLE client_files DROP CONSTRAINT IF EXISTS client_files_file_number_file_sub_key"
    };
    for (const char* msql : pg_migs) {
      if (!exec_sql(msql, {}, &err_out)) {
        exec_sql("SELECT pg_advisory_unlock(72109481)");
        return false;
      }
    }
    std::string pg_ignore;
    exec_sql(
      "DO $$ DECLARE r RECORD; BEGIN "
      "FOR r IN SELECT conname, conrelid::regclass::text AS tbl FROM pg_constraint "
      "WHERE contype = 'u' AND conrelid IN ('clients'::regclass, 'client_files'::regclass) "
      "AND pg_get_constraintdef(oid) LIKE '%file_number%' LOOP "
      "EXECUTE 'ALTER TABLE ' || r.tbl || ' DROP CONSTRAINT ' || quote_ident(r.conname); "
      "END LOOP; END $$;",
      {}, &pg_ignore);
    // Support legacy PostgreSQL user_client_files tables created with a client_id column
    exec_sql(
      "DO $$ BEGIN "
      "IF EXISTS (SELECT 1 FROM pg_attribute WHERE attrelid = to_regclass('user_client_files') "
      "AND attname = 'client_id' AND NOT attisdropped) THEN "
      "UPDATE user_client_files ucf SET client_id = cf.client_id "
      "FROM client_files cf WHERE cf.id = ucf.file_id AND ucf.client_id IS NULL; "
      "BEGIN "
      "ALTER TABLE user_client_files ALTER COLUMN client_id DROP NOT NULL; "
      "EXCEPTION WHEN OTHERS THEN NULL; "
      "END; "
      "END IF; END $$;",
      {}, &pg_ignore);
  } else {
    std::string ignore_err;
    exec_sql("ALTER TABLE users ADD COLUMN can_view_phone INTEGER NOT NULL DEFAULT 1", {}, &ignore_err);
    exec_sql("ALTER TABLE users ADD COLUMN can_view_national_id INTEGER NOT NULL DEFAULT 1", {}, &ignore_err);
    exec_sql("ALTER TABLE users ADD COLUMN can_view_tax_number INTEGER NOT NULL DEFAULT 1", {}, &ignore_err);
    exec_sql("ALTER TABLE users ADD COLUMN can_view_commercial_register INTEGER NOT NULL DEFAULT 1", {}, &ignore_err);
    exec_sql("ALTER TABLE users ADD COLUMN can_view_address INTEGER NOT NULL DEFAULT 1", {}, &ignore_err);
    exec_sql("ALTER TABLE users ADD COLUMN can_view_tax_office INTEGER NOT NULL DEFAULT 1", {}, &ignore_err);
    exec_sql("ALTER TABLE users ADD COLUMN can_view_portals INTEGER NOT NULL DEFAULT 1", {}, &ignore_err);
    exec_sql("ALTER TABLE users ADD COLUMN can_view_reports INTEGER NOT NULL DEFAULT 1", {}, &ignore_err);
    exec_sql("ALTER TABLE clients ADD COLUMN address TEXT NOT NULL DEFAULT ''", {}, &ignore_err);
    exec_sql("ALTER TABLE clients ADD COLUMN national_id TEXT NOT NULL DEFAULT ''", {}, &ignore_err);
    exec_sql("ALTER TABLE clients ADD COLUMN tax_office TEXT NOT NULL DEFAULT ''", {}, &ignore_err);
    exec_sql("ALTER TABLE clients ADD COLUMN legal_entity TEXT NOT NULL DEFAULT ''", {}, &ignore_err);
    exec_sql("ALTER TABLE documents ADD COLUMN doc_date TEXT NOT NULL DEFAULT ''", {}, &ignore_err);
    exec_sql("ALTER TABLE documents ADD COLUMN is_deleted INTEGER NOT NULL DEFAULT 0", {}, &ignore_err);
    exec_sql("ALTER TABLE documents ADD COLUMN deleted_at TEXT NOT NULL DEFAULT ''", {}, &ignore_err);
    exec_sql("ALTER TABLE documents ADD COLUMN deleted_ts INTEGER NOT NULL DEFAULT 0", {}, &ignore_err);
    exec_sql("ALTER TABLE documents ADD COLUMN deleted_by TEXT NOT NULL DEFAULT ''", {}, &ignore_err);

    // Migrate legacy SQLite tables that enforced UNIQUE(file_number, file_sub) so different clients can share file numbers
    auto tbl_sql = query_rows("SELECT name, sql FROM sqlite_master WHERE type='table' AND name IN ('clients','client_files')");
    bool need_clients_mig = false;
    bool need_cf_mig = false;
    for (const auto& r : tbl_sql) {
      std::string tname = r.at("name").as_string();
      std::string tsql = to_lower_ascii(r.at("sql").as_string());
      if (tsql.find("unique") != std::string::npos && tsql.find("file_number") != std::string::npos) {
        if (tname == "clients") need_clients_mig = true;
        else if (tname == "client_files") need_cf_mig = true;
      }
    }
    if (need_clients_mig || need_cf_mig) {
      exec_sql("PRAGMA foreign_keys = OFF", {}, &ignore_err);
      if (exec_sql("BEGIN IMMEDIATE", {}, &ignore_err)) {
        bool mig_ok = true;
        if (need_clients_mig) {
          mig_ok = mig_ok && exec_sql(
            "CREATE TABLE clients__new ("
            "id INTEGER PRIMARY KEY AUTOINCREMENT,"
            "client_name TEXT NOT NULL,"
            "file_number TEXT NOT NULL,"
            "file_sub TEXT NOT NULL DEFAULT '',"
            "tax_number TEXT NOT NULL,"
            "commercial_register TEXT NOT NULL DEFAULT '',"
            "national_id TEXT NOT NULL DEFAULT '',"
            "activity TEXT NOT NULL DEFAULT '',"
            "phone TEXT NOT NULL DEFAULT '',"
            "contact_person TEXT NOT NULL DEFAULT '',"
            "address TEXT NOT NULL DEFAULT '',"
            "tax_office TEXT NOT NULL DEFAULT '',"
            "legal_entity TEXT NOT NULL DEFAULT '',"
            "notes TEXT NOT NULL DEFAULT '',"
            "archived INTEGER NOT NULL DEFAULT 0,"
            "is_vat INTEGER NOT NULL DEFAULT 0,"
            "is_withholding INTEGER NOT NULL DEFAULT 0,"
            "display_order INTEGER NOT NULL DEFAULT 0,"
            "created_at TEXT DEFAULT CURRENT_TIMESTAMP)", {}, &ignore_err);
          mig_ok = mig_ok && exec_sql(
            "INSERT INTO clients__new (id, client_name, file_number, file_sub, tax_number, commercial_register, national_id, activity, phone, contact_person, address, tax_office, legal_entity, notes, archived, is_vat, is_withholding, display_order, created_at) "
            "SELECT id, client_name, file_number, file_sub, tax_number, commercial_register, COALESCE(national_id, ''), activity, phone, contact_person, address, COALESCE(tax_office, ''), COALESCE(legal_entity, ''), notes, archived, is_vat, is_withholding, display_order, created_at FROM clients",
            {}, &ignore_err);
          mig_ok = mig_ok && exec_sql("DROP TABLE clients", {}, &ignore_err);
          mig_ok = mig_ok && exec_sql("ALTER TABLE clients__new RENAME TO clients", {}, &ignore_err);
        }
        if (need_cf_mig) {
          mig_ok = mig_ok && exec_sql(
            "CREATE TABLE client_files__new ("
            "id INTEGER PRIMARY KEY AUTOINCREMENT,"
            "client_id INTEGER NOT NULL REFERENCES clients(id) ON DELETE CASCADE,"
            "file_number TEXT NOT NULL,"
            "file_sub TEXT NOT NULL DEFAULT '',"
            "label TEXT NOT NULL DEFAULT '',"
            "is_hidden INTEGER NOT NULL DEFAULT 0,"
            "is_primary INTEGER NOT NULL DEFAULT 0,"
            "sort_order INTEGER NOT NULL DEFAULT 0,"
            "created_at TEXT DEFAULT CURRENT_TIMESTAMP)", {}, &ignore_err);
          mig_ok = mig_ok && exec_sql(
            "INSERT INTO client_files__new (id, client_id, file_number, file_sub, label, is_hidden, is_primary, sort_order, created_at) "
            "SELECT id, client_id, file_number, file_sub, label, is_hidden, is_primary, sort_order, created_at FROM client_files",
            {}, &ignore_err);
          mig_ok = mig_ok && exec_sql("DROP TABLE client_files", {}, &ignore_err);
          mig_ok = mig_ok && exec_sql("ALTER TABLE client_files__new RENAME TO client_files", {}, &ignore_err);
          mig_ok = mig_ok && exec_sql("CREATE INDEX IF NOT EXISTS idx_client_files_cid ON client_files(client_id)", {}, &ignore_err);
        }
        if (mig_ok) exec_sql("COMMIT", {}, &ignore_err);
        else exec_sql("ROLLBACK", {}, &ignore_err);
      }
      exec_sql("PRAGMA foreign_keys = ON", {}, &ignore_err);
    }
  }
  if (!is_pg()) {
    // Added after the legacy table rebuild above so the new columns are never lost.
    std::string ign;
    exec_sql("ALTER TABLE users ADD COLUMN email TEXT NOT NULL DEFAULT ''", {}, &ign);
    exec_sql("ALTER TABLE clients ADD COLUMN whatsapp_number TEXT NOT NULL DEFAULT ''", {}, &ign);
    exec_sql("ALTER TABLE clients ADD COLUMN contact_email TEXT NOT NULL DEFAULT ''", {}, &ign);
  }
  for (const auto& idx_stmt : sql_compat::post_migration_index_statements()) {
    if (!exec_sql(idx_stmt, {}, &err_out)) {
      if (is_pg()) exec_sql("SELECT pg_advisory_unlock(72109481)");
      return false;
    }
  }
  // Upgrade legacy sub-files that only had a single placeholder folder so every file has full default folder hierarchy
  {
    auto legacy_subs = query_rows(
      "SELECT cf.client_id, cf.id AS file_id FROM client_files cf "
      "WHERE cf.is_primary = 0 AND NOT EXISTS ("
      "  SELECT 1 FROM folders f WHERE f.client_id = cf.client_id AND COALESCE(f.file_id, 0) = cf.id "
      "  AND f.folder_name NOT LIKE 'ملف %' AND f.folder_name <> 'مستندات الملف'"
      ")");
    for (const auto& r : legacy_subs) {
      ensure_file_default_folders(r.at("client_id").as_int(0), r.at("file_id").as_int(0), false);
    }
  }
  purge_expired_trash();
  // Ensure default admin exists only if users table is empty
  auto rows = query_rows("SELECT COUNT(*) AS cnt FROM users", {}, &err_out);
  if (!rows.empty() && rows[0]["cnt"].as_int(0) == 0) {
    exec_sql(
      "INSERT INTO users (username, password_hash, role, can_add, can_edit, can_delete, can_upload, client_scope, is_active) "
      "VALUES (?, ?, 'admin', 1, 1, 1, 1, 'all', 1)",
      {DbParam::from_text("admin"), DbParam::from_text(crypto::hash_password("admin"))});
  }
  if (is_pg()) {
    exec_sql("SELECT pg_advisory_unlock(72109481)");
  }
  return true;
}

bool DbEngine::init_runtime(const std::string& app_dir, std::string& err_out) {
  std::lock_guard<std::recursive_mutex> lk(mu_);
  app_dir_ = app_dir;
  load_office_config();
  return ensure_schema(err_out);
}

void DbEngine::bump_sync() {
  if (bulk_batch_) return;
  exec_sql("UPDATE sync_meta SET version = version + 1, updated_at = CURRENT_TIMESTAMP WHERE id = 1");
}

void DbEngine::log_action(const std::string& username, const std::string& action, const std::string& details) {
  if (bulk_batch_) return;
  exec_sql("INSERT INTO audit_log (ts, username, action, details) VALUES (?, ?, ?, ?)",
           {DbParam::from_text(now_iso()),
            DbParam::from_text(username.empty() ? "system" : username),
            DbParam::from_text(action),
            DbParam::from_text(details)});
}

bool DbEngine::begin_tx() {
  std::lock_guard<std::recursive_mutex> lk(mu_);
  return exec_sql(is_pg() ? "BEGIN" : "BEGIN IMMEDIATE");
}

void DbEngine::commit_tx() {
  std::lock_guard<std::recursive_mutex> lk(mu_);
  exec_sql("COMMIT");
}

void DbEngine::rollback_tx() {
  std::lock_guard<std::recursive_mutex> lk(mu_);
  exec_sql("ROLLBACK");
}

int64_t DbEngine::get_sync_version() {
  auto rows = query_rows("SELECT version FROM sync_meta WHERE id = 1");
  return rows.empty() ? 1 : rows[0]["version"].as_int(1);
}

bool DbEngine::is_admin_user(const std::string& actor_username) {
  std::string clean = trim_str(actor_username);
  if (clean.empty()) return false;
  auto rows = query_rows("SELECT role, is_active FROM users WHERE username = ?", {DbParam::from_text(clean)});
  if (rows.empty()) return false;
  return rows[0]["role"].as_string() == "admin" && rows[0]["is_active"].as_int(1) != 0;
}

bool DbEngine::has_user_permission(const std::string& actor_username, const std::string& perm_col) {
  std::string clean = trim_str(actor_username);
  if (clean.empty()) return false;
  auto rows = query_rows(
    "SELECT role, is_active, can_add, can_edit, can_delete, can_upload, "
    "COALESCE(can_view_phone, 1) AS can_view_phone, "
    "COALESCE(can_view_national_id, 1) AS can_view_national_id, "
    "COALESCE(can_view_tax_number, 1) AS can_view_tax_number, "
    "COALESCE(can_view_commercial_register, 1) AS can_view_commercial_register, "
    "COALESCE(can_view_address, 1) AS can_view_address, "
    "COALESCE(can_view_tax_office, 1) AS can_view_tax_office, "
    "COALESCE(can_view_portals, 1) AS can_view_portals, "
    "COALESCE(can_view_reports, 1) AS can_view_reports "
    "FROM users WHERE username = ?",
    {DbParam::from_text(clean)});
  if (rows.empty()) return false;
  if (rows[0]["is_active"].as_int(1) == 0) return false;
  if (rows[0]["role"].as_string() == "admin") return true;
  if (perm_col == "can_add" || perm_col == "can_edit" || perm_col == "can_delete" || perm_col == "can_upload") {
    return rows[0][perm_col].as_int(0) != 0;
  }
  if (perm_col.rfind("can_view_", 0) == 0 && rows[0].count(perm_col)) {
    return rows[0][perm_col].as_int(1) != 0;
  }
  return true;
}

JsonValue DbEngine::get_runtime_info() const {
  std::lock_guard<std::recursive_mutex> lk(mu_);
  JsonValue ab = JsonValue::object();
  ab["enabled"] = auto_backup_cfg_.enabled;
  ab["interval_days"] = static_cast<int64_t>(auto_backup_cfg_.interval_days);
  ab["folder"] = auto_backup_cfg_.folder;
  ab["last_backup_ts"] = auto_backup_cfg_.last_backup_ts;
  ab["last_backup_at"] = auto_backup_cfg_.last_backup_at;
  ab["last_backup_file"] = auto_backup_cfg_.last_backup_file;

  JsonValue obj = JsonValue::object();
  obj["version"] = CLIENIX_APP_VERSION;
  obj["backend"] = backend_;
  obj["data_dir"] = data_dir_;
  obj["archive_dir"] = archive_dir_;
  obj["postgres_host"] = pg_cfg_.host;
  obj["postgres_port"] = static_cast<int64_t>(pg_cfg_.port);
  obj["postgres_dbname"] = pg_cfg_.dbname;
  obj["postgres_user"] = pg_cfg_.user;
  obj["postgres_sslmode"] = pg_cfg_.sslmode;
  obj["auto_backup"] = ab;
  obj["licensing"] = licensing::license_status_json();
  return obj;
}

JsonValue DbEngine::get_ui_prefs() const {
  std::string raw = read_text_file(ui_prefs_file_path());
  bool ok = false;
  JsonValue val = JsonValue::parse(raw, &ok);
  if (ok && val.is_object()) return val;
  JsonValue def = JsonValue::object();
  def["theme"] = "light";
  return def;
}

bool DbEngine::save_ui_prefs(const JsonValue& prefs) {
  return write_text_file_atomic(ui_prefs_file_path(), prefs.dump(2));
}

JsonValue DbEngine::load_login_prefs() const {
  JsonValue empty = JsonValue::object();
  empty["remember"] = false;
  empty["username"] = "";
  empty["password"] = "";

  std::string raw = read_text_file(login_prefs_file_path());
  if (raw.empty()) return empty;
  bool ok = false;
  JsonValue data = JsonValue::parse(raw, &ok);
  if (!ok || !data.is_object() || !data.get("remember").as_bool(false)) return empty;

  std::string uname = crypto::dpapi_unprotect(data.get("username_enc").as_string());
  if (uname.empty()) uname = trim_str(data.get("username").as_string());
  std::string pwd = crypto::dpapi_unprotect(data.get("password_enc").as_string());
  if (uname.empty()) return empty;

  JsonValue out = JsonValue::object();
  out["remember"] = true;
  out["username"] = uname;
  out["password"] = pwd;
  return out;
}

bool DbEngine::save_login_prefs(bool remember, const std::string& username, const std::string& password) {
  std::string u = trim_str(username);
  if (!remember || u.empty()) {
    std::error_code ec;
    fs::remove(u8p(login_prefs_file_path()), ec);
    if (!app_dir_.empty()) {
      fs::remove(u8p(app_dir_) / "login_prefs.json", ec);
    }
    return true;
  }
  JsonValue payload = JsonValue::object();
  payload["version"] = static_cast<int64_t>(2);
  payload["device_only"] = true;
  payload["remember"] = true;
  payload["username_enc"] = crypto::dpapi_protect(u);
  payload["password_enc"] = password.empty() ? "" : crypto::dpapi_protect(password);
  return write_text_file_atomic(login_prefs_file_path(), payload.dump(2));
}

bool DbEngine::test_postgres(const PgConfig& cfg, std::string& msg_out) {
#ifdef CLIENIX_HAS_LIBPQ
  std::string ci = build_pg_conninfo(cfg);
  PGconn* conn = PQconnectdb(ci.c_str());
  if (!conn || PQstatus(conn) != CONNECTION_OK) {
    msg_out = conn ? PQerrorMessage(conn) : "تعذر الاتصال بخادم PostgreSQL";
    if (conn) PQfinish(conn);
    return false;
  }
  PGresult* r = PQexec(conn, "SELECT version()");
  std::string ver = (PQresultStatus(r) == PGRES_TUPLES_OK && PQntuples(r) > 0) ? PQgetvalue(r, 0, 0) : "PostgreSQL";
  PQclear(r);
  PQfinish(conn);
  msg_out = "تم الاتصال بنجاح: " + ver;
  return true;
#else
  (void)cfg;
  msg_out = "مكتبة libpq غير متوفرة في هذا البناء.";
  return false;
#endif
}

bool DbEngine::set_db_config(const std::string& backend,
                             const PgConfig& cfg,
                             const std::string& data_dir,
                             std::string& err_out) {
  std::lock_guard<std::recursive_mutex> lk(mu_);
  std::string old_backend = backend_;
  PgConfig old_pg = pg_cfg_;
  std::string old_data_dir = data_dir_;

  backend_ = (to_lower_ascii(backend) == "postgres") ? "postgres" : "sqlite";
  pg_cfg_ = cfg;
  data_dir_ = trim_str(data_dir).empty() ? app_dir_ : trim_str(data_dir);
  db_path_ = p8(u8p(data_dir_) / "archive.db");
  archive_dir_ = p8(u8p(data_dir_) / "Archive");
  impl_->close_connections();

  if (!ensure_schema(err_out)) {
    backend_ = old_backend;
    pg_cfg_ = old_pg;
    data_dir_ = old_data_dir;
    db_path_ = p8(u8p(data_dir_) / "archive.db");
    archive_dir_ = p8(u8p(data_dir_) / "Archive");
    impl_->close_connections();
    return false;
  }

  std::error_code ec;
  fs::create_directories(u8p(archive_dir_), ec);
  save_office_config();
  return true;
}

bool DbEngine::migrate_sqlite_to_postgres(const std::string& sqlite_path,
                                          const PgConfig& cfg,
                                          std::string& summary_out) {
#if defined(CLIENIX_HAS_SQLITE) && defined(CLIENIX_HAS_LIBPQ)
  if (!fs::exists(u8p(sqlite_path))) {
    summary_out = "ملف قاعدة البيانات غير موجود: " + sqlite_path;
    return false;
  }
  sqlite3* src = nullptr;
  if (sqlite3_open_v2(sqlite_path.c_str(), &src, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
    summary_out = "تعذر فتح ملف archive.db.";
    if (src) sqlite3_close(src);
    return false;
  }

  std::lock_guard<std::recursive_mutex> lk(mu_);
  std::string old_bk = backend_;
  PgConfig old_cfg = pg_cfg_;
  backend_ = "postgres";
  pg_cfg_ = cfg;
  impl_->close_connections();

  std::string err;
  if (!ensure_schema(err)) {
    sqlite3_close(src);
    backend_ = old_bk;
    pg_cfg_ = old_cfg;
    impl_->close_connections();
    summary_out = "تعذر تهيئة جداول PostgreSQL: " + err;
    return false;
  }

  const std::vector<std::string> tables = {
    "users", "clients", "client_files", "folders", "documents",
    "document_text_index", "client_portals", "client_reports", "reminders", "user_clients", "user_client_files",
    "custom_client_fields", "client_custom_values", "audit_log", "user_presence"
  };

  int64_t total_rows = 0;
  for (const auto& tbl : tables) {
    sqlite3_stmt* stmt = nullptr;
    std::string q = "SELECT * FROM " + tbl;
    if (tbl == "folders") q += " ORDER BY COALESCE(parent_id, 0) ASC, id ASC";
    if (sqlite3_prepare_v2(src, q.c_str(), -1, &stmt, nullptr) != SQLITE_OK) continue;

    int cols = sqlite3_column_count(stmt);
    std::string col_names, placeholders;
    for (int i = 0; i < cols; ++i) {
      if (i > 0) { col_names += ", "; placeholders += ", "; }
      col_names += sqlite3_column_name(stmt, i);
      placeholders += "?";
    }
    std::string ins = "INSERT INTO " + tbl + " (" + col_names + ") VALUES (" + placeholders + ") ON CONFLICT DO NOTHING";

    while (sqlite3_step(stmt) == SQLITE_ROW) {
      std::vector<DbParam> params;
      for (int i = 0; i < cols; ++i) {
        int t = sqlite3_column_type(stmt, i);
        if (t == SQLITE_NULL) params.push_back(DbParam::null());
        else if (t == SQLITE_INTEGER) params.push_back(DbParam::from_int(sqlite3_column_int64(stmt, i)));
        else if (t == SQLITE_FLOAT) params.push_back(DbParam::from_double(sqlite3_column_double(stmt, i)));
        else {
          const unsigned char* txt = sqlite3_column_text(stmt, i);
          int sz = sqlite3_column_bytes(stmt, i);
          params.push_back(DbParam::from_text(std::string(reinterpret_cast<const char*>(txt), static_cast<size_t>(sz))));
        }
      }
      if (exec_sql(ins, params)) ++total_rows;
    }
    sqlite3_finalize(stmt);

    // Sync PostgreSQL serial sequence safely
    exec_sql("SELECT setval(pg_get_serial_sequence('" + tbl + "', 'id'), COALESCE((SELECT MAX(id) FROM " + tbl + "), 1), true)");
  }

  sqlite3_close(src);
  bump_sync();
  backend_ = old_bk;
  pg_cfg_ = old_cfg;
  impl_->close_connections();

  summary_out = "تم ترحيل " + std::to_string(total_rows) + " سجل بنجاح إلى خادم PostgreSQL.";
  return true;
#else
  (void)sqlite_path; (void)cfg;
  summary_out = "الترحيل غير متاح بدون SQLite و PostgreSQL.";
  return false;
#endif
}

JsonValue DbEngine::verify_user(const std::string& username, const std::string& password) {
  std::string u = trim_str(username);
  if (u.size() < 4 || password.size() < 4) {
    return make_error("اسم المستخدم وكلمة المرور لازم يكونوا 4 حروف على الأقل.");
  }
  auto rows = query_rows(
    "SELECT id, username, password_hash, role, can_add, can_edit, can_delete, can_upload, client_scope, is_active, "
    "COALESCE(can_view_phone, 1) AS can_view_phone, "
    "COALESCE(can_view_national_id, 1) AS can_view_national_id, "
    "COALESCE(can_view_tax_number, 1) AS can_view_tax_number, "
    "COALESCE(can_view_commercial_register, 1) AS can_view_commercial_register, "
    "COALESCE(can_view_address, 1) AS can_view_address, "
    "COALESCE(can_view_tax_office, 1) AS can_view_tax_office, "
    "COALESCE(can_view_portals, 1) AS can_view_portals, "
    "COALESCE(can_view_reports, 1) AS can_view_reports, "
    "COALESCE(email, '') AS email, avatar_b64 FROM users WHERE username = ?",
    {DbParam::from_text(u)});
  if (rows.empty()) {
    return make_error("اسم المستخدم أو كلمة المرور غير صحيحة.");
  }
  const auto& r = rows[0];
  if (r.at("is_active").as_int(1) == 0) {
    return make_error("هذا الحساب معطّل حاليًا. تواصل مع المدير العام.");
  }
  bool upgrade = false;
  if (!crypto::verify_password_hash(password, r.at("password_hash").as_string(), upgrade)) {
    return make_error("اسم المستخدم أو كلمة المرور غير صحيحة.");
  }
  if (upgrade) {
    exec_sql("UPDATE users SET password_hash = ? WHERE id = ?",
             {DbParam::from_text(crypto::hash_password(password)), DbParam::from_int(r.at("id").as_int())});
  }
  update_user_presence(u, true);
  log_action(u, "تسجيل الدخول", "دخول من جهاز " + get_computer_name_utf8());

  bool is_adm = (r.at("role").as_string() == "admin");
  JsonValue user = JsonValue::object();
  user["id"] = r.at("id");
  user["username"] = r.at("username");
  user["role"] = r.at("role");
  user["role_label"] = role_label_ar(r.at("role").as_string());
  user["can_add"] = is_adm || (r.at("can_add").as_int(0) != 0);
  user["can_edit"] = is_adm || (r.at("can_edit").as_int(0) != 0);
  user["can_delete"] = is_adm || (r.at("can_delete").as_int(0) != 0);
  user["can_upload"] = is_adm || (r.at("can_upload").as_int(0) != 0);
  user["can_view_phone"] = is_adm || (r.at("can_view_phone").as_int(1) != 0);
  user["can_view_national_id"] = is_adm || (r.at("can_view_national_id").as_int(1) != 0);
  user["can_view_tax_number"] = is_adm || (r.at("can_view_tax_number").as_int(1) != 0);
  user["can_view_commercial_register"] = is_adm || (r.at("can_view_commercial_register").as_int(1) != 0);
  user["can_view_address"] = is_adm || (r.at("can_view_address").as_int(1) != 0);
  user["can_view_tax_office"] = is_adm || (r.at("can_view_tax_office").as_int(1) != 0);
  user["can_view_portals"] = is_adm || (r.at("can_view_portals").as_int(1) != 0);
  user["can_view_reports"] = is_adm || (r.at("can_view_reports").as_int(1) != 0);
  user["client_scope"] = r.at("client_scope");
  user["avatar_b64"] = r.at("avatar_b64");
  user["email"] = r.at("email");

  auto max_aud = query_rows("SELECT COALESCE(MAX(id), 0) AS mid FROM audit_log");
  int64_t latest_aud = max_aud.empty() ? 0 : max_aud[0]["mid"].as_int(0);

  JsonValue res = make_ok();
  res["user"] = user;
  res["latest_audit_id"] = latest_aud;
  res["sync_version"] = get_sync_version();
  return res;
}

JsonValue DbEngine::check_user_status(const std::string& username) {
  auto rows = query_rows("SELECT is_active FROM users WHERE username = ?", {DbParam::from_text(username)});
  auto max_aud = query_rows("SELECT COALESCE(MAX(id), 0) AS mid FROM audit_log");
  int64_t sv = get_sync_version();
  {
    std::lock_guard<std::mutex> lk(scope_cache_mu_);
    if (sv != last_scope_sync_ver_) {
      scope_cache_.clear();
      last_scope_sync_ver_ = sv;
    }
  }
  JsonValue res = make_ok();
  res["exists"] = !rows.empty();
  res["active"] = !rows.empty() && rows[0]["is_active"].as_int(1) != 0;
  res["sync_version"] = sv;
  res["latest_audit_id"] = max_aud.empty() ? static_cast<int64_t>(0) : max_aud[0]["mid"].as_int(0);
  return res;
}

void DbEngine::update_user_presence(const std::string& username, bool online) {
  if (username.empty()) return;
  exec_sql(
    "INSERT INTO user_presence (username, is_online, last_seen_ts, device_name, updated_at) VALUES (?, ?, ?, ?, CURRENT_TIMESTAMP) "
    "ON CONFLICT(username) DO UPDATE SET is_online = excluded.is_online, last_seen_ts = excluded.last_seen_ts, device_name = excluded.device_name, updated_at = CURRENT_TIMESTAMP",
    {DbParam::from_text(username),
     DbParam::from_int(online ? 1 : 0),
     DbParam::from_double(static_cast<double>(epoch_seconds())),
     DbParam::from_text(get_computer_name_utf8())});
}

int64_t DbEngine::get_or_create_folder(int64_t client_id, int64_t parent_id, int64_t file_id, const std::string& name) {
  std::string sql = "SELECT id FROM folders WHERE client_id = ? AND COALESCE(parent_id,0) = ? AND COALESCE(file_id,0) = ? AND folder_name = ?";
  auto rows = query_rows(sql, {
    DbParam::from_int(client_id),
    DbParam::from_int(parent_id),
    DbParam::from_int(file_id),
    DbParam::from_text(name)
  });
  if (!rows.empty()) return rows[0]["id"].as_int(0);

  return insert_returning_id(
    "INSERT INTO folders (client_id, parent_id, file_id, folder_name) VALUES (?, ?, ?, ?)",
    {DbParam::from_int(client_id),
     parent_id > 0 ? DbParam::from_int(parent_id) : DbParam::null(),
     file_id > 0 ? DbParam::from_int(file_id) : DbParam::null(),
     DbParam::from_text(name)});
}

void DbEngine::ensure_file_default_folders(int64_t client_id, int64_t file_id, bool is_primary_file, bool is_vat, bool is_withholding) {
  auto ensure = [&](int64_t parent_id, const std::string& name, const std::string& legacy_name) -> int64_t {
    auto find_existing = [&](const std::string& fname) -> int64_t {
      if (fname.empty()) return 0;
      std::string sql = "SELECT id FROM folders WHERE client_id = ? AND folder_name = ? AND ";
      sql += (parent_id > 0) ? "parent_id = ? " : "parent_id IS NULL ";
      if (is_primary_file && file_id > 0) {
        sql += "AND (COALESCE(file_id, 0) = ? OR COALESCE(file_id, 0) = 0)";
      } else {
        sql += "AND COALESCE(file_id, 0) = ?";
      }
      sql += " ORDER BY id ASC LIMIT 1";
      std::vector<DbParam> params = {DbParam::from_int(client_id), DbParam::from_text(fname)};
      if (parent_id > 0) params.push_back(DbParam::from_int(parent_id));
      params.push_back(DbParam::from_int(file_id));
      auto ex = query_rows(sql, params);
      return ex.empty() ? 0 : ex[0]["id"].as_int(0);
    };

    if (int64_t existing = find_existing(name); existing > 0) return existing;
    if (int64_t leg = find_existing(legacy_name); leg > 0) return leg;
    return get_or_create_folder(client_id, parent_id, file_id, name);
  };

  int64_t tax_id = ensure(0, "الضرائب", "");
  if (tax_id > 0) {
    for (const char* sub : {"حصر", "فحص", "حجز", "إقرارات الضرائب العامة"}) ensure(tax_id, sub, "");
    if (is_vat) ensure(tax_id, "ق. م", "قيمة مضافة");
    if (is_withholding) ensure(tax_id, "خصم وتحصيل", "الخصم والتحصيل");
  }

  ensure(0, "الغرفة والسجل", "");

  int64_t contracts_id = ensure(0, "العقود وبيانات العميل", "");
  if (contracts_id > 0) {
    ensure(contracts_id, "بطايق شخصية", "البطايق الشخصية");
    ensure(contracts_id, "العقود والايصالات الاخرى", "العقود");
    ensure(contracts_id, "التوكيلات", "");
  }

  int64_t ins_id = ensure(0, "التأمينات", "");
  if (ins_id > 0) {
    for (const char* sub : {"النماذج", "كشوف صرف المرتبات", "استمارة (1)", "استمارة (2)", "استمارة (6)"}) ensure(ins_id, sub, "");
  }
}

void DbEngine::ensure_client_default_folders(int64_t client_id, bool is_vat, bool is_withholding) {
  auto cfs = query_rows("SELECT id, is_primary FROM client_files WHERE client_id = ? ORDER BY is_primary DESC, sort_order ASC, id ASC",
                        {DbParam::from_int(client_id)});
  if (cfs.empty()) {
    ensure_file_default_folders(client_id, 0, true, is_vat, is_withholding);
    return;
  }
  for (size_t i = 0; i < cfs.size(); ++i) {
    int64_t fid = cfs[i]["id"].as_int(0);
    bool is_prim = (cfs[i]["is_primary"].as_int(0) != 0) || (i == 0);
    ensure_file_default_folders(client_id, fid, is_prim, is_vat, is_withholding);
  }
}

namespace {
struct UserViewPerms {
  bool phone = true;
  bool national_id = true;
  bool tax_number = true;
  bool commercial_register = true;
  bool address = true;
  bool tax_office = true;
  bool portals = true;
  bool reports = true;
};

UserViewPerms resolve_view_perms(const DbRow* row) {
  UserViewPerms vp;
  if (!row) return vp;
  auto role_it = row->find("role");
  if (role_it != row->end() && role_it->second.as_string() == "admin") return vp;
  auto flag = [&](const char* col) {
    auto it = row->find(col);
    return (it == row->end()) ? true : (it->second.as_int(1) != 0);
  };
  vp.phone = flag("can_view_phone");
  vp.national_id = flag("can_view_national_id");
  vp.tax_number = flag("can_view_tax_number");
  vp.commercial_register = flag("can_view_commercial_register");
  vp.address = flag("can_view_address");
  vp.tax_office = flag("can_view_tax_office");
  vp.portals = flag("can_view_portals");
  vp.reports = flag("can_view_reports");
  return vp;
}

void mask_client_row(DbRow& r, const UserViewPerms& vp) {
  if (!vp.phone) { r["phone"] = ""; r["whatsapp_number"] = ""; r["contact_email"] = ""; }
  if (!vp.national_id) r["national_id"] = "";
  if (!vp.tax_number) r["tax_number"] = "";
  if (!vp.commercial_register) r["commercial_register"] = "";
  if (!vp.address) r["address"] = "";
  if (!vp.tax_office) r["tax_office"] = "";
}
} // namespace

// ---- File-level restrictions (STRICT MANDATORY ALLOWLIST) --------------------
// A restricted user (client_scope = selected) may ONLY see files explicitly
// listed in user_client_files. Missing rows NEVER grant access to all files.
void DbEngine::invalidate_scope_cache() {
  std::lock_guard<std::mutex> lk(scope_cache_mu_);
  scope_cache_.clear();
  last_scope_sync_ver_ = 0;
}

static constexpr int kScopeCacheSeconds = 2;

std::set<int64_t> DbEngine::denied_file_ids(const std::string& actor_username) {
  {
    std::lock_guard<std::mutex> lk(scope_cache_mu_);
    auto it = scope_cache_.find(actor_username);
    if (it != scope_cache_.end() &&
        std::chrono::steady_clock::now() - it->second.at < std::chrono::seconds(kScopeCacheSeconds)) {
      return it->second.denied_files;
    }
  }
  std::set<int64_t> result = compute_denied_file_ids_uncached(actor_username);
  {
    std::lock_guard<std::mutex> lk(scope_cache_mu_);
    ScopeCacheEntry e;
    e.at = std::chrono::steady_clock::now();
    e.denied_files = result;
    scope_cache_[actor_username] = std::move(e);
  }
  return result;
}

std::set<int64_t> DbEngine::compute_denied_file_ids_uncached(const std::string& actor_username) {
  std::set<int64_t> denied;
  if (actor_username.empty()) return denied;
  auto urows = query_rows("SELECT id, role, client_scope FROM users WHERE username = ?", {DbParam::from_text(actor_username)});
  if (urows.empty()) return denied;
  if (urows[0]["role"].as_string() == "admin" || urows[0]["client_scope"].as_string() != "selected") return denied;
  int64_t uid = urows[0]["id"].as_int(0);

  std::set<int64_t> allowed_cids;
  for (const auto& uc : query_rows("SELECT client_id FROM user_clients WHERE user_id = ?", {DbParam::from_int(uid)})) {
    allowed_cids.insert(uc.at("client_id").as_int(0));
  }

  std::set<int64_t> allowed_files;
  auto allowed_rows = query_rows(
    "SELECT ucf.file_id AS file_id, cf.client_id AS client_id FROM user_client_files ucf "
    "JOIN client_files cf ON cf.id = ucf.file_id WHERE ucf.user_id = ?",
    {DbParam::from_int(uid)});
  for (const auto& r : allowed_rows) {
    int64_t cid = r.at("client_id").as_int(0);
    if (allowed_cids.count(cid)) {
      allowed_files.insert(r.at("file_id").as_int(0));
    }
  }

  auto all_files = query_rows("SELECT id, client_id FROM client_files");
  for (const auto& f : all_files) {
    int64_t fid = f.at("id").as_int(0);
    int64_t cid = f.at("client_id").as_int(0);
    if (allowed_cids.count(cid) && !allowed_files.count(fid)) {
      denied.insert(fid);
    }
  }
  return denied;
}

std::set<int64_t> DbEngine::denied_folder_ids(const std::string& actor_username) {
  std::set<int64_t> denied_files = denied_file_ids(actor_username);
  if (denied_files.empty()) return {};
  {
    std::lock_guard<std::mutex> lk(scope_cache_mu_);
    auto it = scope_cache_.find(actor_username);
    if (it != scope_cache_.end() && it->second.folders_ready) return it->second.denied_folders;
  }
  std::set<int64_t> out = compute_denied_folder_ids_uncached(denied_files);
  {
    std::lock_guard<std::mutex> lk(scope_cache_mu_);
    auto it = scope_cache_.find(actor_username);
    if (it != scope_cache_.end()) { it->second.denied_folders = out; it->second.folders_ready = true; }
  }
  return out;
}

std::set<int64_t> DbEngine::compute_denied_folder_ids_uncached(const std::set<int64_t>& denied_files) {
  std::set<int64_t> out;

  std::unordered_map<int64_t, int64_t> primary_by_client;
  for (const auto& r : query_rows("SELECT id, client_id FROM client_files WHERE is_primary = 1")) {
    primary_by_client[r.at("client_id").as_int(0)] = r.at("id").as_int(0);
  }

  struct FolderInfo { int64_t id; int64_t parent; };
  std::vector<FolderInfo> pending;
  for (const auto& r : query_rows("SELECT id, client_id, parent_id, file_id FROM folders")) {
    int64_t id = r.at("id").as_int(0);
    int64_t file_id = r.at("file_id").as_int(0);
    if (file_id <= 0) {
      auto it = primary_by_client.find(r.at("client_id").as_int(0));
      if (it != primary_by_client.end()) file_id = it->second;
    }
    if (denied_files.count(file_id)) out.insert(id);
    else pending.push_back({id, r.at("parent_id").as_int(0)});
  }
  // Children of a hidden folder stay hidden too.
  bool changed = true;
  while (changed) {
    changed = false;
    for (const auto& p : pending) {
      if (p.parent > 0 && out.count(p.parent) && !out.count(p.id)) { out.insert(p.id); changed = true; }
    }
  }
  return out;
}

bool DbEngine::is_client_file_restricted(int64_t client_id, const std::string& actor_username) {
  if (actor_username.empty() || client_id <= 0) return false;
  auto urows = query_rows("SELECT id, role, client_scope FROM users WHERE username = ?", {DbParam::from_text(actor_username)});
  if (urows.empty()) return false;
  if (urows[0]["role"].as_string() == "admin" || urows[0]["client_scope"].as_string() != "selected") return false;
  const std::set<int64_t> denied = denied_file_ids(actor_username);
  if (denied.empty()) return false;
  auto cf = query_rows("SELECT id FROM client_files WHERE client_id = ?", {DbParam::from_int(client_id)});
  for (const auto& f : cf) {
    if (denied.count(f.at("id").as_int(0))) return true;
  }
  return false;
}

bool DbEngine::can_actor_access_client(int64_t client_id, const std::string& actor_username) {
  std::string actor = trim_str(actor_username);
  if (actor.empty()) return true;
  auto urows = query_rows("SELECT id, role, client_scope FROM users WHERE username = ?", {DbParam::from_text(actor)});
  if (urows.empty()) return false;
  if (urows[0]["role"].as_string() == "admin" || urows[0]["client_scope"].as_string() != "selected") return true;
  int64_t uid = urows[0]["id"].as_int(0);
  auto uc = query_rows("SELECT 1 FROM user_clients WHERE user_id = ? AND client_id = ? LIMIT 1",
                       {DbParam::from_int(uid), DbParam::from_int(client_id)});
  return !uc.empty();
}

bool DbEngine::can_actor_access_file(int64_t client_id, int64_t file_id, const std::string& actor_username) {
  if (!can_actor_access_client(client_id, actor_username)) return false;
  std::string actor = trim_str(actor_username);
  if (actor.empty()) return true;
  const std::set<int64_t> denied_files = denied_file_ids(actor);
  if (denied_files.empty()) return true;
  int64_t target_fid = file_id;
  if (target_fid <= 0) {
    auto pf = query_rows("SELECT id FROM client_files WHERE client_id = ? AND is_primary = 1 LIMIT 1",
                         {DbParam::from_int(client_id)});
    if (!pf.empty()) target_fid = pf[0]["id"].as_int(0);
  }
  if (target_fid > 0 && denied_files.count(target_fid)) return false;
  return true;
}

bool DbEngine::can_actor_access_folder(int64_t client_id, int64_t folder_id, const std::string& actor_username) {
  if (!can_actor_access_client(client_id, actor_username)) return false;
  std::string actor = trim_str(actor_username);
  if (actor.empty()) return true;
  if (folder_id <= 0) return can_actor_access_file(client_id, 0, actor);
  const std::set<int64_t> denied_folders = denied_folder_ids(actor);
  return denied_folders.count(folder_id) == 0;
}

static std::string int_list_sql(const std::set<int64_t>& ids) {
  std::string s;
  for (int64_t v : ids) { if (!s.empty()) s += ","; s += std::to_string(v); }
  return s;
}

bool DbEngine::file_scope_denied(const std::string& actor_username, const std::string& method, const JsonValue& p, std::string& err) {
  const std::set<int64_t> denied_files = denied_file_ids(actor_username);
  if (denied_files.empty()) return false;
  const std::string kNoAccess = "ليس لديك صلاحية على هذا الملف.";

  int64_t file_id = p.get("file_id").as_int(0);
  if (file_id > 0 && denied_files.count(file_id)) { err = kNoAccess; return true; }

  int64_t folder_id = p.get("folder_id").as_int(0);
  int64_t parent_id = p.get("parent_id").as_int(0);
  int64_t doc_id = p.get("doc_id").as_int(0);
  if (folder_id > 0 || parent_id > 0 || doc_id > 0) {
    const std::set<int64_t> denied_folders = denied_folder_ids(actor_username);
    if (folder_id > 0 && denied_folders.count(folder_id)) { err = kNoAccess; return true; }
    if (parent_id > 0 && denied_folders.count(parent_id)) { err = kNoAccess; return true; }
    if (doc_id > 0) {
      auto dr = query_rows("SELECT folder_id FROM documents WHERE id = ?", {DbParam::from_int(doc_id)});
      if (!dr.empty()) {
        int64_t dfid = dr[0]["folder_id"].as_int(0);
        if (dfid > 0 && denied_folders.count(dfid)) { err = kNoAccess; return true; }
      }
    }
  }

  int64_t client_id = p.get("client_id").as_int(0);
  const bool whole_client = (method == "delete_client" || method == "set_client_archived" || method == "add_client_file");
  if (client_id > 0 && whole_client) {
    auto fr = query_rows("SELECT id FROM client_files WHERE client_id = ?", {DbParam::from_int(client_id)});
    for (const auto& f : fr) {
      if (denied_files.count(f.at("id").as_int(0))) {
        err = "لا يمكنك تنفيذ هذا الإجراء لأن صلاحيتك على بعض ملفات هذا العميل فقط.";
        return true;
      }
    }
  }
  return false;
}

JsonValue DbEngine::list_clients(bool archived_only, const std::string& actor_username) {
  auto urows = query_rows(
    "SELECT id, role, client_scope, "
    "COALESCE(can_view_phone, 1) AS can_view_phone, COALESCE(can_view_national_id, 1) AS can_view_national_id, "
    "COALESCE(can_view_tax_number, 1) AS can_view_tax_number, COALESCE(can_view_commercial_register, 1) AS can_view_commercial_register, "
    "COALESCE(can_view_address, 1) AS can_view_address, COALESCE(can_view_tax_office, 1) AS can_view_tax_office, "
    "COALESCE(can_view_portals, 1) AS can_view_portals, COALESCE(can_view_reports, 1) AS can_view_reports "
    "FROM users WHERE username = ?",
    {DbParam::from_text(actor_username)});
  bool restricted = (!urows.empty() && urows[0]["role"].as_string() != "admin" && urows[0]["client_scope"].as_string() == "selected");
  int64_t uid = urows.empty() ? 0 : urows[0]["id"].as_int(0);
  UserViewPerms vp = resolve_view_perms(urows.empty() ? nullptr : &urows[0]);

  std::string sql =
    "SELECT c.id, c.client_name, c.file_number, c.file_sub, c.tax_number, c.commercial_register, COALESCE(c.national_id, '') AS national_id, "
    "c.activity, c.phone, COALESCE(c.whatsapp_number, '') AS whatsapp_number, COALESCE(c.contact_email, '') AS contact_email, c.contact_person, c.address, COALESCE(c.tax_office, '') AS tax_office, COALESCE(c.legal_entity, '') AS legal_entity, c.notes, c.archived, c.is_vat, c.is_withholding, c.display_order "
    "FROM clients c WHERE c.archived = ? ";
  if (restricted) {
    sql += "AND c.id IN (SELECT client_id FROM user_clients WHERE user_id = ?) ";
  }
  sql += "ORDER BY c.display_order ASC, c.id ASC";

  std::vector<DbParam> params = {DbParam::from_int(archived_only ? 1 : 0)};
  if (restricted) params.push_back(DbParam::from_int(uid));

  auto rows = query_rows(sql, params);
  const std::set<int64_t> denied_files = denied_file_ids(actor_username);
  const std::set<int64_t> denied_folders = denied_folder_ids(actor_username);
  std::set<int64_t> primary_denied_clients;
  if (!denied_files.empty()) {
    for (const auto& pf : query_rows("SELECT id, client_id FROM client_files WHERE is_primary = 1")) {
      if (denied_files.count(pf.at("id").as_int(0))) {
        primary_denied_clients.insert(pf.at("client_id").as_int(0));
      }
    }
  }
  std::set<int64_t> file_limited_clients;
  if (restricted && !denied_files.empty()) {
    for (const auto& cf : query_rows("SELECT id, client_id FROM client_files")) {
      if (denied_files.count(cf.at("id").as_int(0))) {
        file_limited_clients.insert(cf.at("client_id").as_int(0));
      }
    }
  }

  std::string doc_cnt_sql = "SELECT client_id, COUNT(*) AS cnt FROM documents WHERE COALESCE(is_deleted, 0) = 0 ";
  if (!denied_folders.empty()) doc_cnt_sql += "AND (folder_id IS NULL OR folder_id NOT IN (" + int_list_sql(denied_folders) + ")) ";
  if (!primary_denied_clients.empty()) {
    doc_cnt_sql += "AND (folder_id IS NOT NULL OR client_id NOT IN (" + int_list_sql(primary_denied_clients) + ")) ";
  }
  doc_cnt_sql += "GROUP BY client_id";
  auto doc_cnt_rows = query_rows(doc_cnt_sql);
  auto rem_cnt_rows = query_rows("SELECT client_id, COUNT(*) AS cnt FROM reminders WHERE done = 0 GROUP BY client_id");
  auto custom_vals = query_rows("SELECT client_id, field_key, field_value FROM client_custom_values");
  auto all_files = query_rows("SELECT id, client_id, file_number, file_sub, label, is_hidden, is_primary FROM client_files ORDER BY is_primary DESC, sort_order ASC, id ASC");

  std::unordered_map<int64_t, int64_t> doc_counts;
  doc_counts.reserve(doc_cnt_rows.size());
  for (const auto& dc : doc_cnt_rows) {
    doc_counts[dc.at("client_id").as_int(0)] = dc.at("cnt").as_int(0);
  }

  std::unordered_map<int64_t, int64_t> rem_counts;
  rem_counts.reserve(rem_cnt_rows.size());
  for (const auto& rc : rem_cnt_rows) {
    rem_counts[rc.at("client_id").as_int(0)] = rc.at("cnt").as_int(0);
  }

  std::unordered_map<int64_t, JsonValue> cf_by_client;
  cf_by_client.reserve(rows.size());
  for (const auto& cv : custom_vals) {
    int64_t cid = cv.at("client_id").as_int(0);
    auto it = cf_by_client.find(cid);
    if (it == cf_by_client.end()) it = cf_by_client.emplace(cid, JsonValue::object()).first;
    it->second[cv.at("field_key").as_string()] = cv.at("field_value");
  }

  std::unordered_map<int64_t, JsonValue> files_by_client;
  files_by_client.reserve(rows.size());
  for (const auto& f : all_files) {
    if (denied_files.count(f.at("id").as_int(0))) continue;
    int64_t cid = f.at("client_id").as_int(0);
    auto it = files_by_client.find(cid);
    if (it == files_by_client.end()) it = files_by_client.emplace(cid, JsonValue::array()).first;
    it->second.as_array_mut().push_back(JsonValue(f));
  }

  JsonValue list = JsonValue::array();
  list.as_array_mut().reserve(rows.size());
  for (auto& r : rows) {
    mask_client_row(r, vp);
    int64_t cid = r["id"].as_int(0);
    r["docs_count"] = doc_counts.count(cid) ? doc_counts[cid] : static_cast<int64_t>(0);
    r["open_reminders"] = rem_counts.count(cid) ? rem_counts[cid] : static_cast<int64_t>(0);
    auto cf_it = cf_by_client.find(cid);
    r["custom_fields"] = (cf_it != cf_by_client.end()) ? std::move(cf_it->second) : JsonValue::object();
    auto fl_it = files_by_client.find(cid);
    r["files"] = (fl_it != files_by_client.end()) ? std::move(fl_it->second) : JsonValue::array();
    r["has_restricted_files"] = (file_limited_clients.count(cid) > 0 || primary_denied_clients.count(cid) > 0);
    if (primary_denied_clients.count(cid) > 0) {
      const auto& vis_arr = r["files"].as_array();
      if (!vis_arr.empty()) {
        r["file_number"] = vis_arr[0].get("file_number");
        r["file_sub"] = vis_arr[0].get("file_sub");
      } else {
        r["file_number"] = "—";
        r["file_sub"] = "";
      }
    }
    list.as_array_mut().push_back(JsonValue(std::move(r)));
  }

  auto count_for = [&](int archived_flag) -> int64_t {
    std::string csql = "SELECT COUNT(*) AS cnt FROM clients c WHERE c.archived = ? ";
    std::vector<DbParam> cp = {DbParam::from_int(archived_flag)};
    if (restricted) {
      csql += "AND c.id IN (SELECT client_id FROM user_clients WHERE user_id = ?) ";
      cp.push_back(DbParam::from_int(uid));
    }
    auto cr = query_rows(csql, cp);
    return cr.empty() ? 0 : cr[0]["cnt"].as_int(0);
  };

  JsonValue res = make_ok();
  res["clients"] = list;
  res["active_total"] = count_for(0);
  res["archived_total"] = count_for(1);
  res["custom_columns"] = list_custom_fields().get("fields");
  return res;
}

JsonValue DbEngine::get_client_details(int64_t client_id, const std::string& actor_username) {
  if (!can_actor_access_client(client_id, actor_username)) {
    return make_error("ليست لديك صلاحية الاطلاع على هذا العميل.");
  }
  auto rows = query_rows("SELECT * FROM clients WHERE id = ?", {DbParam::from_int(client_id)});
  if (rows.empty()) return make_error("العميل غير موجود.");

  UserViewPerms vp;
  if (!trim_str(actor_username).empty()) {
    auto urows = query_rows(
      "SELECT role, COALESCE(can_view_phone, 1) AS can_view_phone, COALESCE(can_view_national_id, 1) AS can_view_national_id, "
      "COALESCE(can_view_tax_number, 1) AS can_view_tax_number, COALESCE(can_view_commercial_register, 1) AS can_view_commercial_register, "
      "COALESCE(can_view_address, 1) AS can_view_address, COALESCE(can_view_tax_office, 1) AS can_view_tax_office, "
      "COALESCE(can_view_portals, 1) AS can_view_portals, COALESCE(can_view_reports, 1) AS can_view_reports "
      "FROM users WHERE username = ?",
      {DbParam::from_text(trim_str(actor_username))});
    if (!urows.empty()) vp = resolve_view_perms(&urows[0]);
  }
  mask_client_row(rows[0], vp);

  auto files = query_rows(
    "SELECT cf.*, "
    "(SELECT COUNT(*) FROM documents d LEFT JOIN folders fl ON fl.id = d.folder_id "
    " WHERE d.client_id = cf.client_id AND COALESCE(d.is_deleted, 0) = 0 "
    " AND (COALESCE(fl.file_id, 0) = cf.id OR (cf.is_primary = 1 AND (d.folder_id IS NULL OR COALESCE(fl.file_id, 0) = 0)))) AS docs_count "
    "FROM client_files cf WHERE cf.client_id = ? ORDER BY cf.is_primary DESC, cf.sort_order ASC, cf.id ASC",
    {DbParam::from_int(client_id)});
  auto custom_vals = query_rows("SELECT field_key, field_value FROM client_custom_values WHERE client_id = ?",
                                {DbParam::from_int(client_id)});

  const std::set<int64_t> denied_files = denied_file_ids(actor_username);
  const std::set<int64_t> denied_folders = denied_folder_ids(actor_username);
  bool has_restricted_files = is_client_file_restricted(client_id, actor_username);
  bool primary_denied = false;

  JsonValue client = JsonValue(rows[0]);
  JsonValue files_arr = JsonValue::array();
  for (auto& f : files) {
    if (denied_files.count(f.at("id").as_int(0))) {
      has_restricted_files = true;
      if (f.at("is_primary").as_int(0) != 0) primary_denied = true;
      continue;
    }
    files_arr.as_array_mut().push_back(JsonValue(f));
  }
  client["files"] = files_arr;
  client["has_restricted_files"] = has_restricted_files;
  if (primary_denied) {
    if (!files_arr.as_array().empty()) {
      client["file_number"] = files_arr.as_array()[0].get("file_number");
      client["file_sub"] = files_arr.as_array()[0].get("file_sub");
    } else {
      client["file_number"] = "—";
      client["file_sub"] = "";
    }
  }

  JsonValue cv_obj = JsonValue::object();
  for (const auto& cv : custom_vals) {
    cv_obj[cv.at("field_key").as_string()] = cv.at("field_value");
  }
  client["custom_fields"] = cv_obj;
  std::string dc_sql = "SELECT COUNT(*) AS cnt FROM documents WHERE client_id = ? AND COALESCE(is_deleted, 0) = 0 ";
  if (!denied_folders.empty()) {
    dc_sql += "AND (folder_id IS NULL OR folder_id NOT IN (" + int_list_sql(denied_folders) + ")) ";
  }
  if (primary_denied) {
    dc_sql += "AND folder_id IS NOT NULL ";
  }
  auto dc = query_rows(dc_sql, {DbParam::from_int(client_id)});
  client["docs_total"] = static_cast<int64_t>(dc.empty() ? 0 : dc[0]["cnt"].as_int(0));

  JsonValue res = make_ok();
  res["client"] = client;
  return res;
}

JsonValue DbEngine::add_client(const JsonValue& payload, const std::string& actor_username) {
  std::string name = trim_str(payload.get("client_name").as_string());
  std::string file_no = sql_compat::normalize_digits(trim_str(payload.get("file_number").as_string()));
  std::string file_sub = sql_compat::normalize_digits(trim_str(payload.get("file_sub").as_string()));
  std::string tax_raw = payload.get("tax_number").as_string();
  std::string comm = sql_compat::normalize_digits(trim_str(payload.get("commercial_register").as_string()));
  std::string nat_id = sql_compat::normalize_digits(trim_str(payload.get("national_id").as_string()));
  std::string tax_office = trim_str(payload.get("tax_office").as_string());
  std::string legal_entity = sql_compat::normalize_legal_entity(trim_str(payload.get("legal_entity").as_string()));

  if (name.empty() || file_no.empty()) {
    return make_error("يرجى إدخال اسم العميل ورقم الملف.");
  }
  std::string tax, tax_err;
  if (!sql_compat::validate_tax_number(tax_raw, tax, tax_err)) {
    return make_error(tax_err);
  }

  // File numbers may repeat across different clients; only tax_number is unique per client.
  // If tax_number already exists, attach additional file numbers as sub-files under that existing client.
  auto same_tax = query_rows("SELECT id, client_name, file_number, file_sub, COALESCE(national_id, '') AS national_id, COALESCE(tax_office, '') AS tax_office, COALESCE(legal_entity, '') AS legal_entity, is_vat, is_withholding FROM clients WHERE tax_number = ? ORDER BY id ASC LIMIT 1",
                             {DbParam::from_text(tax)});
  if (!same_tax.empty()) {
    int64_t existing_cid = same_tax[0]["id"].as_int(0);
    std::string existing_name = same_tax[0]["client_name"].as_string();
    if (!trim_str(actor_username).empty() &&
        (!can_actor_access_client(existing_cid, actor_username) || is_client_file_restricted(existing_cid, actor_username))) {
      return make_error("الرقم الضريبي مسجّل مسبقًا لعميل آخر — لا تملك صلاحية إضافة ملفات فرعية عليه.");
    }
    auto same_client_file = query_rows(
      "SELECT id FROM client_files WHERE client_id = ? AND file_number = ? AND file_sub = ?",
      {DbParam::from_int(existing_cid), DbParam::from_text(file_no), DbParam::from_text(file_sub)});
    if (!same_client_file.empty() ||
        (same_tax[0]["file_number"].as_string() == file_no && same_tax[0]["file_sub"].as_string() == file_sub)) {
      return make_error("رقم التسجيل الضريبي مسجّل مسبقًا للعميل «" + existing_name + "» بنفس رقم الملف.");
    }
    if (!nat_id.empty() && same_tax[0]["national_id"].as_string().empty()) {
      exec_sql("UPDATE clients SET national_id = ? WHERE id = ?", {DbParam::from_text(nat_id), DbParam::from_int(existing_cid)});
    }
    if (!tax_office.empty() && same_tax[0]["tax_office"].as_string().empty()) {
      exec_sql("UPDATE clients SET tax_office = ? WHERE id = ?", {DbParam::from_text(tax_office), DbParam::from_int(existing_cid)});
    }
    if (!legal_entity.empty() && same_tax[0]["legal_entity"].as_string().empty()) {
      exec_sql("UPDATE clients SET legal_entity = ? WHERE id = ?", {DbParam::from_text(legal_entity), DbParam::from_int(existing_cid)});
    }
    auto ord_rows = query_rows("SELECT COALESCE(MAX(sort_order), 0) + 1 AS nxt FROM client_files WHERE client_id = ?",
                               {DbParam::from_int(existing_cid)});
    int64_t sf_ord = ord_rows.empty() ? 1 : ord_rows[0]["nxt"].as_int(1);
    std::string sub_lbl = trim_str(payload.get("label").as_string());
    if (sub_lbl.empty()) sub_lbl = trim_str(payload.get("activity").as_string());
    if (sub_lbl.empty()) sub_lbl = "ملف فرعي";

    std::string ferr;
    int64_t fid = insert_returning_id(
      "INSERT INTO client_files (client_id, file_number, file_sub, label, is_hidden, is_primary, sort_order) VALUES (?, ?, ?, ?, 0, 0, ?)",
      {DbParam::from_int(existing_cid), DbParam::from_text(file_no), DbParam::from_text(file_sub),
       DbParam::from_text(sub_lbl), DbParam::from_int(sf_ord)},
      &ferr);
    if (fid <= 0) return make_error(ferr.empty() ? "تعذر إضافة الملف الفرعي." : ferr);

    bool ex_vat = same_tax[0]["is_vat"].as_int(0) != 0;
    bool ex_wh = same_tax[0]["is_withholding"].as_int(0) != 0;
    ensure_file_default_folders(existing_cid, fid, false, ex_vat, ex_wh);
    log_action(actor_username, "إضافة ملف فرعي بنفس الرقم الضريبي", existing_name + " <- " + file_no);
    bump_sync();

    JsonValue res = make_ok();
    res["client_id"] = existing_cid;
    res["file_id"] = fid;
    res["merged_as_subfile"] = true;
    res["existing_client_name"] = existing_name;
    res["message"] = "الرقم الضريبي مسجّل للعميل «" + existing_name + "» — تم الإبقاء على الملف الرئيسي وإضافة الملف (" + file_no + ") كملف فرعي بمجلداته الكاملة.";
    return res;
  }

  bool is_vat = payload.get("is_vat").as_bool(false);
  bool is_wh = payload.get("is_withholding").as_bool(false);
  bool archived = payload.get("archived").as_bool(false);
  auto max_ord = query_rows("SELECT COALESCE(MAX(display_order), 0) + 1 AS nxt FROM clients");
  int64_t next_order = max_ord.empty() ? 1 : max_ord[0]["nxt"].as_int(1);

  std::string err;
  int64_t cid = insert_returning_id(
    "INSERT INTO clients (client_name, file_number, file_sub, tax_number, commercial_register, national_id, activity, phone, whatsapp_number, contact_email, contact_person, address, tax_office, legal_entity, notes, archived, is_vat, is_withholding, display_order) "
    "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
    {DbParam::from_text(name), DbParam::from_text(file_no), DbParam::from_text(file_sub),
     DbParam::from_text(tax), DbParam::from_text(comm), DbParam::from_text(nat_id),
     DbParam::from_text(trim_str(payload.get("activity").as_string())),
     DbParam::from_text(sql_compat::normalize_digits(trim_str(payload.get("phone").as_string()))),
     DbParam::from_text(sql_compat::normalize_digits(trim_str(payload.get("whatsapp_number").as_string()))),
     DbParam::from_text(trim_str(payload.get("contact_email").as_string())),
     DbParam::from_text(trim_str(payload.get("contact_person").as_string())),
     DbParam::from_text(trim_str(payload.get("address").as_string())),
     DbParam::from_text(tax_office),
     DbParam::from_text(legal_entity),
     DbParam::from_text(trim_str(payload.get("notes").as_string())),
     DbParam::from_int(archived ? 1 : 0),
     DbParam::from_int(is_vat ? 1 : 0), DbParam::from_int(is_wh ? 1 : 0), DbParam::from_int(next_order)},
    &err);
  if (cid <= 0) return make_error(err.empty() ? "تعذر إضافة العميل." : err);

  insert_returning_id(
    "INSERT INTO client_files (client_id, file_number, file_sub, label, is_hidden, is_primary, sort_order) VALUES (?, ?, ?, 'الملف الأساسي', 0, 1, 0)",
    {DbParam::from_int(cid), DbParam::from_text(file_no), DbParam::from_text(file_sub)});

  ensure_client_default_folders(cid, is_vat, is_wh);

  if (payload.get("custom_fields").is_object()) {
    for (const auto& [k, v] : payload.get("custom_fields").as_object()) {
      exec_sql("INSERT INTO client_custom_values (client_id, field_key, field_value) VALUES (?, ?, ?) "
               "ON CONFLICT(client_id, field_key) DO UPDATE SET field_value = excluded.field_value",
               {DbParam::from_int(cid), DbParam::from_text(k), DbParam::from_text(v.as_string())});
    }
  }

  fs::path client_disk = u8p(archive_dir_) / u8p(sql_compat::safe_fs_name(file_no + (file_sub.empty() ? "" : "_" + file_sub) + " - " + name));
  std::error_code ec;
  fs::create_directories(client_disk, ec);

  log_action(actor_username, "إضافة عميل", name + " (" + file_no + ")");
  bump_sync();

  JsonValue res = make_ok();
  res["client_id"] = cid;
  return res;
}

JsonValue DbEngine::update_client(int64_t client_id, const JsonValue& payload, const std::string& actor_username) {
  auto existing_rows = query_rows("SELECT * FROM clients WHERE id = ?", {DbParam::from_int(client_id)});
  if (existing_rows.empty()) return make_error("العميل غير موجود.");

  UserViewPerms vp;
  if (!trim_str(actor_username).empty()) {
    auto urows = query_rows(
      "SELECT role, COALESCE(can_view_phone, 1) AS can_view_phone, COALESCE(can_view_national_id, 1) AS can_view_national_id, "
      "COALESCE(can_view_tax_number, 1) AS can_view_tax_number, COALESCE(can_view_commercial_register, 1) AS can_view_commercial_register, "
      "COALESCE(can_view_address, 1) AS can_view_address, COALESCE(can_view_tax_office, 1) AS can_view_tax_office "
      "FROM users WHERE username = ?",
      {DbParam::from_text(trim_str(actor_username))});
    if (!urows.empty()) vp = resolve_view_perms(&urows[0]);
  }

  bool file_restricted = is_client_file_restricted(client_id, actor_username);
  std::string name = trim_str(payload.get("client_name").as_string());
  std::string file_no = file_restricted
    ? existing_rows[0]["file_number"].as_string()
    : sql_compat::normalize_digits(trim_str(payload.get("file_number").as_string()));
  std::string file_sub = file_restricted
    ? existing_rows[0]["file_sub"].as_string()
    : sql_compat::normalize_digits(trim_str(payload.get("file_sub").as_string()));
  if (name.empty() || file_no.empty()) {
    return make_error("يرجى إدخال اسم العميل ورقم الملف.");
  }

  std::string tax = existing_rows[0]["tax_number"].as_string();
  if (vp.tax_number) {
    std::string tax_raw = payload.get("tax_number").as_string();
    std::string tax_err;
    if (!sql_compat::validate_tax_number(tax_raw, tax, tax_err)) {
      return make_error(tax_err);
    }
    auto dup_tax = query_rows("SELECT id, client_name FROM clients WHERE tax_number = ? AND id <> ?",
                              {DbParam::from_text(tax), DbParam::from_int(client_id)});
    if (!dup_tax.empty()) {
      return make_error("رقم التسجيل الضريبي مسجّل مسبقًا للعميل «" + dup_tax[0]["client_name"].as_string() + "» ولا يمكن تكراره.");
    }
  }

  std::string comm = vp.commercial_register
    ? sql_compat::normalize_digits(trim_str(payload.get("commercial_register").as_string()))
    : existing_rows[0]["commercial_register"].as_string();
  std::string nat_id = vp.national_id
    ? sql_compat::normalize_digits(trim_str(payload.get("national_id").as_string()))
    : existing_rows[0]["national_id"].as_string();
  std::string phone = vp.phone
    ? sql_compat::normalize_digits(trim_str(payload.get("phone").as_string()))
    : existing_rows[0]["phone"].as_string();
  std::string whatsapp = vp.phone
    ? sql_compat::normalize_digits(trim_str(payload.get("whatsapp_number").as_string()))
    : existing_rows[0]["whatsapp_number"].as_string();
  std::string contact_email = vp.phone
    ? trim_str(payload.get("contact_email").as_string())
    : existing_rows[0]["contact_email"].as_string();
  std::string address = vp.address
    ? trim_str(payload.get("address").as_string())
    : existing_rows[0]["address"].as_string();
  std::string tax_office = vp.tax_office
    ? trim_str(payload.get("tax_office").as_string())
    : existing_rows[0]["tax_office"].as_string();
  std::string legal_entity = sql_compat::normalize_legal_entity(trim_str(payload.get("legal_entity").as_string()));

  bool is_vat = payload.get("is_vat").as_bool(false);
  bool is_wh = payload.get("is_withholding").as_bool(false);
  std::string err;
  if (!exec_sql(
        "UPDATE clients SET client_name=?, file_number=?, file_sub=?, tax_number=?, commercial_register=?, national_id=?, activity=?, phone=?, whatsapp_number=?, contact_email=?, contact_person=?, address=?, tax_office=?, legal_entity=?, notes=?, is_vat=?, is_withholding=? WHERE id=?",
        {DbParam::from_text(name), DbParam::from_text(file_no), DbParam::from_text(file_sub),
         DbParam::from_text(tax), DbParam::from_text(comm), DbParam::from_text(nat_id),
         DbParam::from_text(trim_str(payload.get("activity").as_string())),
         DbParam::from_text(phone),
         DbParam::from_text(whatsapp),
         DbParam::from_text(contact_email),
         DbParam::from_text(trim_str(payload.get("contact_person").as_string())),
         DbParam::from_text(address),
         DbParam::from_text(tax_office),
         DbParam::from_text(legal_entity),
         DbParam::from_text(trim_str(payload.get("notes").as_string())),
         DbParam::from_int(is_vat ? 1 : 0), DbParam::from_int(is_wh ? 1 : 0),
         DbParam::from_int(client_id)}, &err)) {
    return make_error(err);
  }
  if (!file_restricted) {
    exec_sql("UPDATE client_files SET file_number=?, file_sub=? WHERE client_id=? AND is_primary=1",
             {DbParam::from_text(file_no), DbParam::from_text(file_sub), DbParam::from_int(client_id)});
  }

  // When VAT or withholding tax is enabled during edit, ensure their subfolders exist inside الضرائب for all client files
  if (is_vat || is_wh) {
    ensure_client_default_folders(client_id, is_vat, is_wh);
  }

  if (payload.get("custom_fields").is_object()) {
    for (const auto& [k, v] : payload.get("custom_fields").as_object()) {
      exec_sql("INSERT INTO client_custom_values (client_id, field_key, field_value) VALUES (?, ?, ?) "
               "ON CONFLICT(client_id, field_key) DO UPDATE SET field_value = excluded.field_value",
               {DbParam::from_int(client_id), DbParam::from_text(k), DbParam::from_text(v.as_string())});
    }
  }
  log_action(actor_username, "تعديل بيانات عميل", name);
  bump_sync();
  return make_ok();
}

JsonValue DbEngine::set_client_archived(int64_t client_id, bool archived, const std::string& actor_username) {
  exec_sql("UPDATE clients SET archived = ? WHERE id = ?",
           {DbParam::from_int(archived ? 1 : 0), DbParam::from_int(client_id)});
  log_action(actor_username, archived ? "أرشفة عميل" : "استعادة عميل من الأرشيف", "ID=" + std::to_string(client_id));
  bump_sync();
  return make_ok();
}

JsonValue DbEngine::delete_client(int64_t client_id, const std::string& actor_username) {
  if (!is_admin_user(actor_username)) {
    return make_error("حذف العملاء متاح للمدير العام فقط.");
  }
  auto cl = query_rows("SELECT client_name, file_number FROM clients WHERE id = ?", {DbParam::from_int(client_id)});
  if (cl.empty()) return make_error("العميل غير موجود.");

  auto docs = query_rows("SELECT id FROM documents WHERE client_id = ?", {DbParam::from_int(client_id)});
  for (const auto& d : docs) {
    std::string abs = resolve_doc_abs_path(d.at("id").as_int(0));
    if (!abs.empty()) {
      std::error_code ec;
      fs::remove(u8p(abs), ec);
    }
  }

  std::string err;
  if (!exec_sql("DELETE FROM clients WHERE id = ?", {DbParam::from_int(client_id)}, &err)) {
    return make_error(err.empty() ? "تعذر حذف العميل." : err);
  }
  log_action(actor_username, "حذف عميل", cl[0]["client_name"].as_string() + " (" + cl[0]["file_number"].as_string() + ")");
  bump_sync();
  return make_ok();
}

JsonValue DbEngine::delete_clients_without_documents(int archived_filter, const std::string& actor_username) {
  if (!is_admin_user(actor_username)) {
    return make_error("حذف العملاء دفعة واحدة متاح للمدير العام فقط.");
  }

  std::string where_clause = "WHERE NOT EXISTS (SELECT 1 FROM documents d WHERE d.client_id = clients.id) ";
  std::string keep_where = "WHERE EXISTS (SELECT 1 FROM documents d WHERE d.client_id = clients.id) ";
  std::vector<DbParam> params;
  if (archived_filter == 0 || archived_filter == 1) {
    where_clause += "AND archived = ? ";
    keep_where += "AND archived = ? ";
    params.push_back(DbParam::from_int(archived_filter));
  }

  auto to_del = query_rows("SELECT id FROM clients " + where_clause, params);
  auto kept_rows = query_rows("SELECT COUNT(*) AS cnt FROM clients " + keep_where, params);
  int64_t kept_count = kept_rows.empty() ? 0 : kept_rows[0]["cnt"].as_int(0);

  if (to_del.empty()) {
    JsonValue res = make_ok();
    res["deleted"] = static_cast<int64_t>(0);
    res["kept_with_docs"] = kept_count;
    return res;
  }

  std::string err;
  bool in_tx = begin_tx();
  if (!exec_sql("DELETE FROM clients " + where_clause, params, &err)) {
    if (in_tx) rollback_tx();
    return make_error(err.empty() ? "تعذر حذف العملاء الفارغين." : err);
  }
  if (in_tx) commit_tx();

  int64_t deleted_cnt = static_cast<int64_t>(to_del.size());
  log_action(actor_username, "حذف العملاء بدون مستندات",
             "تم حذف " + std::to_string(deleted_cnt) + " عميل بدون مستندات");
  bump_sync();

  JsonValue res = make_ok();
  res["deleted"] = deleted_cnt;
  res["kept_with_docs"] = kept_count;
  return res;
}

JsonValue DbEngine::save_clients_order(const JsonValue& ordered_ids) {
  int64_t idx = 1;
  for (const auto& v : ordered_ids.as_array()) {
    exec_sql("UPDATE clients SET display_order = ? WHERE id = ?",
             {DbParam::from_int(idx++), DbParam::from_int(v.as_int())});
  }
  bump_sync();
  return make_ok();
}

JsonValue DbEngine::add_client_file(int64_t client_id, const JsonValue& payload, const std::string& actor_username) {
  if (!can_actor_access_client(client_id, actor_username) || is_client_file_restricted(client_id, actor_username)) {
    return make_error("ليست لديك صلاحية إضافة ملفات فرعية لهذا العميل.");
  }
  std::string fn = sql_compat::normalize_digits(trim_str(payload.get("file_number").as_string()));
  std::string fs = sql_compat::normalize_digits(trim_str(payload.get("file_sub").as_string()));
  std::string lbl = trim_str(payload.get("label").as_string());
  if (fn.empty()) return make_error("أدخل رقم الملف.");
  auto dup = query_rows("SELECT id FROM client_files WHERE client_id = ? AND file_number = ? AND file_sub = ?",
                        {DbParam::from_int(client_id), DbParam::from_text(fn), DbParam::from_text(fs)});
  if (!dup.empty()) return make_error("رقم الملف مسجّل بالفعل لهذا العميل.");
  auto cl_flags = query_rows("SELECT is_vat, is_withholding FROM clients WHERE id = ?", {DbParam::from_int(client_id)});
  bool is_vat = !cl_flags.empty() && cl_flags[0]["is_vat"].as_int(0) != 0;
  bool is_wh = !cl_flags.empty() && cl_flags[0]["is_withholding"].as_int(0) != 0;
  int64_t fid = insert_returning_id(
    "INSERT INTO client_files (client_id, file_number, file_sub, label, is_hidden, is_primary, sort_order) VALUES (?, ?, ?, ?, 0, 0, 10)",
    {DbParam::from_int(client_id), DbParam::from_text(fn), DbParam::from_text(fs), DbParam::from_text(lbl)});
  if (fid > 0) {
    ensure_file_default_folders(client_id, fid, false, is_vat, is_wh);
  }
  invalidate_scope_cache();
  log_action(actor_username, "إضافة رقم ملف للعميل", fn);
  bump_sync();
  JsonValue res = make_ok();
  res["file_id"] = fid;
  return res;
}

JsonValue DbEngine::toggle_client_file_hidden(int64_t file_id, bool hidden, const std::string& actor_username) {
  auto cf = query_rows("SELECT client_id FROM client_files WHERE id = ?", {DbParam::from_int(file_id)});
  if (!cf.empty()) {
    int64_t cid = cf[0]["client_id"].as_int(0);
    if (!can_actor_access_file(cid, file_id, actor_username) || is_client_file_restricted(cid, actor_username)) {
      return make_error("ليست لديك صلاحية تعديل حالة هذا الملف.");
    }
  }
  exec_sql("UPDATE client_files SET is_hidden = ? WHERE id = ?",
           {DbParam::from_int(hidden ? 1 : 0), DbParam::from_int(file_id)});
  log_action(actor_username, hidden ? "إخفاء ملف" : "إظهار ملف", "file_id=" + std::to_string(file_id));
  bump_sync();
  return make_ok();
}

JsonValue DbEngine::promote_client_file(int64_t client_id, int64_t file_id, const std::string& actor_username) {
  if (!has_user_permission(actor_username, "can_edit") ||
      !can_actor_access_file(client_id, file_id, actor_username) ||
      is_client_file_restricted(client_id, actor_username)) {
    return make_error("ليست لديك صلاحية تحويل الملف الفرعي إلى رئيسي.");
  }
  auto target_rows = query_rows(
    "SELECT id, client_id, file_number, file_sub, label, is_primary FROM client_files WHERE id = ? AND client_id = ?",
    {DbParam::from_int(file_id), DbParam::from_int(client_id)});
  if (target_rows.empty()) {
    return make_error("الملف المحدد غير موجود.");
  }
  if (target_rows[0]["is_primary"].as_int(0) != 0) {
    return make_ok();
  }

  std::string new_fn = target_rows[0]["file_number"].as_string();
  std::string new_fs = target_rows[0]["file_sub"].as_string();
  std::string new_lbl = target_rows[0]["label"].as_string();

  auto old_prims = query_rows(
    "SELECT id, label FROM client_files WHERE client_id = ? AND is_primary = 1",
    {DbParam::from_int(client_id)});
  for (const auto& op : old_prims) {
    int64_t old_pid = op.at("id").as_int(0);
    if (old_pid > 0 && old_pid != file_id) {
      // Preserve any legacy root/sub folders (file_id NULL/0) on the previous primary file before demoting it.
      exec_sql("UPDATE folders SET file_id = ? WHERE client_id = ? AND COALESCE(file_id, 0) = 0",
               {DbParam::from_int(old_pid), DbParam::from_int(client_id)});
      std::string old_lbl = op.at("label").as_string();
      if (old_lbl == "الملف الأساسي") old_lbl = "ملف فرعي";
      exec_sql("UPDATE client_files SET is_primary = 0, sort_order = 10, label = ? WHERE id = ?",
               {DbParam::from_text(old_lbl), DbParam::from_int(old_pid)});
    }
  }

  if (new_lbl.empty() || new_lbl == "ملف فرعي") new_lbl = "الملف الأساسي";
  exec_sql("UPDATE client_files SET is_primary = 1, is_hidden = 0, sort_order = 0, label = ? WHERE id = ?",
           {DbParam::from_text(new_lbl), DbParam::from_int(file_id)});
  exec_sql("UPDATE clients SET file_number = ?, file_sub = ? WHERE id = ?",
           {DbParam::from_text(new_fn), DbParam::from_text(new_fs), DbParam::from_int(client_id)});

  ensure_file_default_folders(client_id, file_id, true);
  log_action(actor_username, "تحويل ملف فرعي لرئيسي", new_fn + (new_fs.empty() ? "" : "/" + new_fs));
  bump_sync();
  return make_ok();
}

JsonValue DbEngine::delete_client_file(int64_t client_id, int64_t file_id, const std::string& actor_username) {
  if (!has_user_permission(actor_username, "can_delete") ||
      !can_actor_access_file(client_id, file_id, actor_username) ||
      is_client_file_restricted(client_id, actor_username)) {
    return make_error("ليست لديك صلاحية حذف الملف الفرعي.");
  }
  auto target_rows = query_rows(
    "SELECT id, client_id, file_number, file_sub, is_primary FROM client_files WHERE id = ? AND client_id = ?",
    {DbParam::from_int(file_id), DbParam::from_int(client_id)});
  if (target_rows.empty()) {
    return make_error("الملف المحدد غير موجود.");
  }
  if (target_rows[0]["is_primary"].as_int(0) != 0) {
    return make_error("لا يمكن حذف الملف الرئيسي للعميل. يمكنك تحويل ملف فرعي آخر إلى رئيسي أولًا.");
  }

  auto doc_cnt = query_rows(
    "SELECT COUNT(*) AS cnt FROM documents d INNER JOIN folders f ON f.id = d.folder_id "
    "WHERE d.client_id = ? AND COALESCE(f.file_id, 0) = ? AND COALESCE(d.is_deleted, 0) = 0",
    {DbParam::from_int(client_id), DbParam::from_int(file_id)});
  int64_t docs = doc_cnt.empty() ? 0 : doc_cnt[0]["cnt"].as_int(0);
  if (docs > 0) {
    return make_error("لا يمكن حذف الملف الفرعي لأنه يحتوي على مستندات (" + std::to_string(docs) + "). احذف المستندات أو انقلها أولًا.");
  }

  // Delete empty folders belonging to this subfile (deepest children first)
  auto file_folders = query_rows(
    "SELECT id FROM folders WHERE client_id = ? AND COALESCE(file_id, 0) = ? ORDER BY COALESCE(parent_id, 0) DESC, id DESC",
    {DbParam::from_int(client_id), DbParam::from_int(file_id)});
  for (const auto& ff : file_folders) {
    int64_t fid = ff.at("id").as_int(0);
    exec_sql("UPDATE documents SET folder_id = NULL WHERE folder_id = ? AND COALESCE(is_deleted, 0) <> 0",
             {DbParam::from_int(fid)});
    exec_sql("DELETE FROM folders WHERE id = ?", {DbParam::from_int(fid)});
  }

  std::string err;
  if (!exec_sql("DELETE FROM client_files WHERE id = ? AND client_id = ?",
                {DbParam::from_int(file_id), DbParam::from_int(client_id)}, &err)) {
    return make_error(err.empty() ? "تعذر حذف الملف الفرعي." : err);
  }

  std::string fn = target_rows[0]["file_number"].as_string();
  std::string fs = target_rows[0]["file_sub"].as_string();
  invalidate_scope_cache();
  log_action(actor_username, "حذف ملف فرعي", fn + (fs.empty() ? "" : "/" + fs));
  bump_sync();
  return make_ok();
}

JsonValue DbEngine::list_custom_fields() {
  auto rows = query_rows("SELECT id, field_key, label, sort_order FROM custom_client_fields ORDER BY sort_order ASC, id ASC");
  JsonValue arr = JsonValue::array();
  for (auto& r : rows) arr.as_array_mut().push_back(JsonValue(r));
  JsonValue res = make_ok();
  res["fields"] = arr;
  return res;
}

JsonValue DbEngine::add_custom_field(const std::string& label, const std::string& actor_username) {
  std::string clean = trim_str(label);
  if (clean.empty()) return make_error("أدخل اسم الحقل المخصص.");
  std::string key = "cf_" + crypto::random_hex(4);
  insert_returning_id("INSERT INTO custom_client_fields (field_key, label, sort_order) VALUES (?, ?, 10)",
                      {DbParam::from_text(key), DbParam::from_text(clean)});
  log_action(actor_username, "إضافة عمود مخصص", clean);
  bump_sync();
  return make_ok();
}

JsonValue DbEngine::delete_custom_field(const std::string& field_key, const std::string& actor_username) {
  exec_sql("DELETE FROM client_custom_values WHERE field_key = ?", {DbParam::from_text(field_key)});
  exec_sql("DELETE FROM custom_client_fields WHERE field_key = ?", {DbParam::from_text(field_key)});
  log_action(actor_username, "حذف عمود مخصص", field_key);
  bump_sync();
  return make_ok();
}

JsonValue DbEngine::list_client_folders(int64_t client_id, const std::string& actor_username) {
  if (!can_actor_access_client(client_id, actor_username)) {
    JsonValue res_empty = make_ok();
    res_empty["folders"] = JsonValue::array();
    return res_empty;
  }
  auto rows = query_rows(
    "SELECT f.id, f.client_id, f.parent_id, f.file_id, f.folder_name, "
    "(SELECT COUNT(*) FROM documents d WHERE d.folder_id = f.id AND COALESCE(d.is_deleted, 0) = 0) AS docs_count, "
    "(SELECT COUNT(*) FROM folders s WHERE s.parent_id = f.id) AS sub_count "
    "FROM folders f WHERE f.client_id = ? ORDER BY COALESCE(f.parent_id, 0) ASC, f.id ASC",
    {DbParam::from_int(client_id)});
  const std::set<int64_t> denied_folders = denied_folder_ids(actor_username);
  JsonValue arr = JsonValue::array();
  for (auto& r : rows) {
    if (!denied_folders.empty() && denied_folders.count(r["id"].as_int(0))) continue;
    arr.as_array_mut().push_back(JsonValue(r));
  }
  JsonValue res = make_ok();
  res["folders"] = arr;
  return res;
}

JsonValue DbEngine::add_folder(int64_t client_id, int64_t parent_id, int64_t file_id, const std::string& name, const std::string& actor_username) {
  if (!can_actor_access_file(client_id, file_id, actor_username) ||
      (parent_id > 0 && !can_actor_access_folder(client_id, parent_id, actor_username))) {
    return make_error("ليست لديك صلاحية إنشاء مجلد داخل هذا الملف.");
  }
  std::string clean = trim_str(name);
  if (clean.empty()) return make_error("أدخل اسم المجلد.");
  int64_t fid = insert_returning_id(
    "INSERT INTO folders (client_id, parent_id, file_id, folder_name) VALUES (?, ?, ?, ?)",
    {DbParam::from_int(client_id),
     parent_id > 0 ? DbParam::from_int(parent_id) : DbParam::null(),
     file_id > 0 ? DbParam::from_int(file_id) : DbParam::null(),
     DbParam::from_text(clean)});
  if (fid <= 0) return make_error("المجلد موجود بالفعل أو تعذر إنشاؤه.");
  log_action(actor_username, "إنشاء مجلد", clean);
  bump_sync();
  JsonValue res = make_ok();
  res["folder_id"] = fid;
  return res;
}

JsonValue DbEngine::rename_folder(int64_t folder_id, const std::string& new_name, const std::string& actor_username) {
  auto frows = query_rows("SELECT client_id FROM folders WHERE id = ?", {DbParam::from_int(folder_id)});
  if (frows.empty()) return make_error("المجلد غير موجود.");
  if (!can_actor_access_folder(frows[0]["client_id"].as_int(0), folder_id, actor_username)) {
    return make_error("ليست لديك صلاحية تعديل هذا المجلد.");
  }
  std::string clean = trim_str(new_name);
  if (clean.empty()) return make_error("أدخل الاسم الجديد.");
  exec_sql("UPDATE folders SET folder_name = ? WHERE id = ?",
           {DbParam::from_text(clean), DbParam::from_int(folder_id)});
  log_action(actor_username, "إعادة تسمية مجلد", clean);
  bump_sync();
  return make_ok();
}

JsonValue DbEngine::delete_folder(int64_t folder_id, const std::string& actor_username) {
  auto frows = query_rows("SELECT client_id FROM folders WHERE id = ?", {DbParam::from_int(folder_id)});
  if (frows.empty()) return make_error("المجلد غير موجود.");
  if (!can_actor_access_folder(frows[0]["client_id"].as_int(0), folder_id, actor_username)) {
    return make_error("ليست لديك صلاحية حذف هذا المجلد.");
  }
  std::vector<int64_t> ids{folder_id};
  for (size_t i = 0; i < ids.size(); ++i) {
    auto kids = query_rows("SELECT id FROM folders WHERE parent_id = ?", {DbParam::from_int(ids[i])});
    for (auto& k : kids) ids.push_back(k["id"].as_int(0));
  }
  int64_t docs = 0;
  for (int64_t id : ids) {
    auto c = query_rows("SELECT COUNT(*) AS cnt FROM documents WHERE folder_id = ? AND COALESCE(is_deleted, 0) = 0", {DbParam::from_int(id)});
    if (!c.empty()) docs += c[0]["cnt"].as_int(0);
  }
  if (docs > 0) {
    return make_error("لا يمكن حذف مجلد يحتوي على مستندات (" + std::to_string(docs) + "). احذف المستندات أو انقلها أولًا.");
  }
  for (size_t i = ids.size(); i > 0; --i) {
    exec_sql("DELETE FROM folders WHERE id = ?", {DbParam::from_int(ids[i - 1])});
  }
  log_action(actor_username, "حذف مجلد", "ID=" + std::to_string(folder_id));
  bump_sync();
  return make_ok();
}

JsonValue DbEngine::restore_default_folders(int64_t client_id, int64_t file_id, const std::string& actor_username) {
  if (!can_actor_access_client(client_id, actor_username)) {
    return make_error("ليست لديك صلاحية الوصول لهذا العميل.");
  }
  auto cl_flags = query_rows("SELECT is_vat, is_withholding FROM clients WHERE id = ?", {DbParam::from_int(client_id)});
  bool is_vat = !cl_flags.empty() && cl_flags[0]["is_vat"].as_int(0) != 0;
  bool is_wh = !cl_flags.empty() && cl_flags[0]["is_withholding"].as_int(0) != 0;
  const std::set<int64_t> denied_files = denied_file_ids(actor_username);
  if (file_id > 0) {
    if (denied_files.count(file_id)) {
      return make_error("ليست لديك صلاحية الوصول لهذا الملف.");
    }
    auto cf = query_rows("SELECT is_primary FROM client_files WHERE id = ? AND client_id = ?",
                         {DbParam::from_int(file_id), DbParam::from_int(client_id)});
    bool is_prim = !cf.empty() && cf[0]["is_primary"].as_int(0) != 0;
    ensure_file_default_folders(client_id, file_id, is_prim, is_vat, is_wh);
  } else {
    auto cfs = query_rows("SELECT id, is_primary FROM client_files WHERE client_id = ? ORDER BY is_primary DESC, sort_order ASC, id ASC",
                          {DbParam::from_int(client_id)});
    if (cfs.empty()) {
      ensure_file_default_folders(client_id, 0, true, is_vat, is_wh);
    } else {
      for (size_t i = 0; i < cfs.size(); ++i) {
        int64_t fid = cfs[i]["id"].as_int(0);
        if (denied_files.count(fid)) continue;
        bool is_prim = (cfs[i]["is_primary"].as_int(0) != 0) || (i == 0);
        ensure_file_default_folders(client_id, fid, is_prim, is_vat, is_wh);
      }
    }
  }
  log_action(actor_username, "استعادة المجلدات الافتراضية", "client=" + std::to_string(client_id) + (file_id > 0 ? (" file=" + std::to_string(file_id)) : ""));
  bump_sync();
  return make_ok();
}

JsonValue DbEngine::list_folder_documents(int64_t client_id, int64_t folder_id, const std::string& actor_username) {
  if (!can_actor_access_folder(client_id, folder_id, actor_username)) {
    JsonValue res_empty = make_ok();
    res_empty["documents"] = JsonValue::array();
    return res_empty;
  }
  std::string sql = "SELECT id, client_id, doc_title, doc_year, COALESCE(doc_date, '') AS doc_date, file_path, uploaded_at, folder_id FROM documents WHERE client_id = ? AND COALESCE(is_deleted, 0) = 0";
  std::vector<DbParam> params = {DbParam::from_int(client_id)};
  if (folder_id > 0) {
    sql += " AND folder_id = ?";
    params.push_back(DbParam::from_int(folder_id));
  } else {
    sql += " AND folder_id IS NULL";
  }
  sql += " ORDER BY COALESCE(NULLIF(doc_date, ''), doc_year) DESC, id DESC";
  auto rows = query_rows(sql, params);
  JsonValue arr = JsonValue::array();
  for (auto& r : rows) arr.as_array_mut().push_back(JsonValue(r));
  JsonValue res = make_ok();
  res["documents"] = arr;
  return res;
}

JsonValue DbEngine::add_documents(int64_t client_id, int64_t folder_id, const std::string& title, const std::string& doc_date,
                                  const std::string& year, const std::vector<std::string>& source_paths, const std::string& actor_username) {
  if (!can_actor_access_folder(client_id, folder_id, actor_username)) {
    return make_error("ليست لديك صلاحية رفع مستندات داخل هذا الملف أو المجلد.");
  }
  if (source_paths.empty()) return make_error("لم يتم اختيار أي ملفات.");
  auto cl = query_rows("SELECT client_name, file_number, file_sub FROM clients WHERE id = ?", {DbParam::from_int(client_id)});
  if (cl.empty()) return make_error("العميل غير موجود.");

  std::string clean_date = trim_str(doc_date);
  std::string effective_year = trim_str(year);
  if (clean_date.size() >= 4 && std::isdigit(static_cast<unsigned char>(clean_date[0])) &&
      std::isdigit(static_cast<unsigned char>(clean_date[1])) &&
      std::isdigit(static_cast<unsigned char>(clean_date[2])) &&
      std::isdigit(static_cast<unsigned char>(clean_date[3]))) {
    effective_year = clean_date.substr(0, 4);
  }
  if (effective_year.empty()) effective_year = now_iso().substr(0, 4);
  if (clean_date.empty()) clean_date = now_iso().substr(0, 10);

  std::string client_dir_name = sql_compat::safe_fs_name(
    cl[0]["file_number"].as_string() +
    (cl[0]["file_sub"].as_string().empty() ? "" : "_" + cl[0]["file_sub"].as_string()) +
    " - " + cl[0]["client_name"].as_string());

  std::string folder_name = "عام";
  if (folder_id > 0) {
    std::vector<std::string> chain;
    int64_t cur = folder_id;
    for (int guard = 0; cur > 0 && guard < 16; ++guard) {
      auto fl = query_rows("SELECT folder_name, parent_id FROM folders WHERE id = ?", {DbParam::from_int(cur)});
      if (fl.empty()) break;
      chain.push_back(sql_compat::safe_fs_name(fl[0]["folder_name"].as_string()));
      cur = fl[0]["parent_id"].as_int(0);
    }
    if (!chain.empty()) {
      folder_name.clear();
      for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
        if (!folder_name.empty()) folder_name += "/";
        folder_name += *it;
      }
    }
  }

  fs::path target_dir = u8p(archive_dir_) / u8p(client_dir_name) / u8p(folder_name) / u8p(sql_compat::safe_fs_name(effective_year));
  std::error_code ec;
  fs::create_directories(target_dir, ec);

  std::lock_guard<std::recursive_mutex> lk(mu_);
  bool in_tx = (!is_pg() && begin_tx());
  int added = 0;
  for (const auto& src_str : source_paths) {
    fs::path src = u8p(src_str);
    if (!fs::exists(src, ec)) continue;
    std::string fname = sql_compat::safe_fs_name(p8(src.filename()));
    fs::path dest = target_dir / u8p(fname);
    int counter = 1;
    while (fs::exists(dest, ec)) {
      dest = target_dir / u8p(p8(src.stem()) + "_" + std::to_string(counter++) + p8(src.extension()));
    }
    if (!fs::copy_file(src, dest, fs::copy_options::overwrite_existing, ec)) continue;

    std::string stored_rel = p8(fs::relative(dest, u8p(data_dir_), ec));
    if (stored_rel.empty() || stored_rel.rfind("..", 0) == 0) stored_rel = p8(dest);

    std::string doc_title = trim_str(title).empty() ? p8(src.stem()) : (source_paths.size() == 1 ? trim_str(title) : trim_str(title) + " - " + p8(src.stem()));
    std::string sys_upload_at = now_iso();
    int64_t did = insert_returning_id(
      "INSERT INTO documents (client_id, doc_title, doc_year, doc_date, file_path, uploaded_at, folder_id) VALUES (?, ?, ?, ?, ?, ?, ?)",
      {DbParam::from_int(client_id),
       DbParam::from_text(doc_title),
       DbParam::from_text(effective_year),
       DbParam::from_text(clean_date),
       DbParam::from_text(stored_rel),
       DbParam::from_text(sys_upload_at),
       folder_id > 0 ? DbParam::from_int(folder_id) : DbParam::null()});

    if (did > 0) {
      std::string ext = to_lower_ascii(p8(src.extension()));
      std::string raw_txt;
      if (ext == ".txt" || ext == ".csv") raw_txt = read_text_file(dest);
      std::string combined = doc_title + " " + clean_date + " " + fname + " " + raw_txt;
      exec_sql(
        "INSERT INTO document_text_index (doc_id, file_size, file_ext, normalized_text, raw_text) VALUES (?, ?, ?, ?, ?) "
        "ON CONFLICT(doc_id) DO UPDATE SET normalized_text = excluded.normalized_text, raw_text = excluded.raw_text",
        {DbParam::from_int(did), DbParam::from_int(static_cast<int64_t>(fs::file_size(dest, ec))),
         DbParam::from_text(ext), DbParam::from_text(to_lower_ascii(combined)), DbParam::from_text(raw_txt)});
      ++added;
    }
  }
  if (in_tx) commit_tx();

  log_action(actor_username, "رفع مستندات", "تم رفع " + std::to_string(added) + " ملف");
  bump_sync();
  JsonValue res = make_ok();
  res["added"] = static_cast<int64_t>(added);
  return res;
}

JsonValue DbEngine::update_document(int64_t doc_id, const std::string& title, const std::string& doc_date,
                                    const std::string& year, int64_t folder_id, const std::string& actor_username) {
  if (!can_actor_access_doc(doc_id, actor_username)) {
    return make_error("ليست لديك صلاحية تعديل هذا المستند.");
  }
  if (folder_id > 0) {
    auto frows = query_rows("SELECT client_id FROM folders WHERE id = ?", {DbParam::from_int(folder_id)});
    if (frows.empty() || !can_actor_access_folder(frows[0]["client_id"].as_int(0), folder_id, actor_username)) {
      return make_error("ليست لديك صلاحية نقل المستند إلى هذا المجلد.");
    }
  }
  std::string clean_title = trim_str(title);
  if (clean_title.empty()) return make_error("أدخل اسم المستند.");

  std::string clean_date = trim_str(doc_date);
  std::string effective_year = trim_str(year);
  if (clean_date.size() >= 4 && std::isdigit(static_cast<unsigned char>(clean_date[0])) &&
      std::isdigit(static_cast<unsigned char>(clean_date[1])) &&
      std::isdigit(static_cast<unsigned char>(clean_date[2])) &&
      std::isdigit(static_cast<unsigned char>(clean_date[3]))) {
    effective_year = clean_date.substr(0, 4);
  }
  if (effective_year.empty()) effective_year = now_iso().substr(0, 4);

  if (folder_id > 0) {
    exec_sql("UPDATE documents SET doc_title = ?, doc_date = ?, doc_year = ?, folder_id = ? WHERE id = ?",
             {DbParam::from_text(clean_title), DbParam::from_text(clean_date), DbParam::from_text(effective_year),
              DbParam::from_int(folder_id), DbParam::from_int(doc_id)});
  } else {
    exec_sql("UPDATE documents SET doc_title = ?, doc_date = ?, doc_year = ? WHERE id = ?",
             {DbParam::from_text(clean_title), DbParam::from_text(clean_date), DbParam::from_text(effective_year),
              DbParam::from_int(doc_id)});
  }

  exec_sql("UPDATE document_text_index SET normalized_text = ? WHERE doc_id = ?",
           {DbParam::from_text(to_lower_ascii(clean_title + " " + clean_date)), DbParam::from_int(doc_id)});

  log_action(actor_username, "تعديل مستند", clean_title);
  bump_sync();
  return make_ok();
}

JsonValue DbEngine::move_document(int64_t doc_id, int64_t target_folder_id, const std::string& actor_username) {
  if (!can_actor_access_doc(doc_id, actor_username)) {
    return make_error("ليست لديك صلاحية نقل هذا المستند.");
  }
  if (target_folder_id > 0) {
    auto frows = query_rows("SELECT client_id FROM folders WHERE id = ?", {DbParam::from_int(target_folder_id)});
    if (frows.empty() || !can_actor_access_folder(frows[0]["client_id"].as_int(0), target_folder_id, actor_username)) {
      return make_error("ليست لديك صلاحية النقل إلى هذا المجلد.");
    }
  } else {
    auto drows = query_rows("SELECT client_id FROM documents WHERE id = ?", {DbParam::from_int(doc_id)});
    if (drows.empty() || !can_actor_access_folder(drows[0]["client_id"].as_int(0), 0, actor_username)) {
      return make_error("ليست لديك صلاحية النقل خارج مجلدات هذا الملف.");
    }
  }
  exec_sql("UPDATE documents SET folder_id = ? WHERE id = ?",
           {target_folder_id > 0 ? DbParam::from_int(target_folder_id) : DbParam::null(), DbParam::from_int(doc_id)});
  log_action(actor_username, "نقل مستند", "doc_id=" + std::to_string(doc_id));
  bump_sync();
  return make_ok();
}

JsonValue DbEngine::delete_document(int64_t doc_id, const std::string& actor_username) {
  if (!can_actor_access_doc(doc_id, actor_username)) {
    return make_error("ليست لديك صلاحية حذف هذا المستند.");
  }
  // Soft delete into 90-day recycle bin (file stays on disk until purged after 90 days or by admin)
  int64_t now_ts = epoch_seconds();
  exec_sql("UPDATE documents SET is_deleted = 1, deleted_at = ?, deleted_ts = ?, deleted_by = ? WHERE id = ?",
           {DbParam::from_text(now_iso()),
            DbParam::from_int(now_ts),
            DbParam::from_text(actor_username),
            DbParam::from_int(doc_id)});
  log_action(actor_username, "نقل مستند إلى سلة المهملات", "doc_id=" + std::to_string(doc_id));
  bump_sync();
  return make_ok();
}

int DbEngine::purge_expired_trash() {
  int64_t cutoff = epoch_seconds() - (90LL * 24LL * 60LL * 60LL);
  auto expired = query_rows(
    "SELECT id FROM documents WHERE COALESCE(is_deleted, 0) = 1 AND deleted_ts > 0 AND deleted_ts <= ?",
    {DbParam::from_int(cutoff)});
  int count = 0;
  for (const auto& r : expired) {
    int64_t did = r.at("id").as_int(0);
    std::string abs = resolve_doc_abs_path(did);
    if (exec_sql("DELETE FROM documents WHERE id = ?", {DbParam::from_int(did)})) {
      if (!abs.empty()) {
        std::error_code ec;
        fs::remove(u8p(abs), ec);
      }
      ++count;
    }
  }
  if (count > 0) bump_sync();
  return count;
}

JsonValue DbEngine::list_trash(const std::string& actor_username) {
  if (!is_admin_user(actor_username)) {
    return make_error("سلة المهملات متاحة للمدير العام فقط.");
  }
  purge_expired_trash();

  std::string sql =
    "SELECT d.id, d.client_id, c.client_name, c.file_number, d.doc_title, d.doc_year, COALESCE(d.doc_date, '') AS doc_date, d.file_path, "
    "d.deleted_at, d.deleted_ts, d.deleted_by, COALESCE(f.folder_name, 'عام') AS folder_name "
    "FROM documents d JOIN clients c ON c.id = d.client_id "
    "LEFT JOIN folders f ON f.id = d.folder_id "
    "WHERE COALESCE(d.is_deleted, 0) = 1 "
    "ORDER BY d.deleted_ts DESC, d.id DESC";

  auto rows = query_rows(sql, {});
  int64_t now_ts = epoch_seconds();
  JsonValue arr = JsonValue::array();
  for (auto& r : rows) {
    int64_t dts = r["deleted_ts"].as_int(now_ts);
    int64_t age_days = (now_ts > dts) ? ((now_ts - dts) / 86400LL) : 0;
    int64_t left = (age_days < 90) ? (90 - age_days) : 0;
    r["days_left"] = left;
    arr.as_array_mut().push_back(JsonValue(std::move(r)));
  }
  JsonValue res = make_ok();
  res["items"] = arr;
  return res;
}

JsonValue DbEngine::restore_document(int64_t doc_id, const std::string& actor_username) {
  if (!is_admin_user(actor_username)) {
    return make_error("استعادة المستندات من سلة المهملات متاحة للمدير العام فقط.");
  }
  auto rows = query_rows("SELECT id, client_id, folder_id, doc_title FROM documents WHERE id = ?", {DbParam::from_int(doc_id)});
  if (rows.empty()) return make_error("المستند غير موجود.");
  int64_t cid = rows[0]["client_id"].as_int(0);
  int64_t fid = rows[0]["folder_id"].as_int(0);
  if (fid > 0) {
    auto fchk = query_rows("SELECT id FROM folders WHERE id = ?", {DbParam::from_int(fid)});
    if (fchk.empty()) fid = 0;
  }
  if (fid <= 0) {
    ensure_client_default_folders(cid, false, false);
    auto roots = query_rows("SELECT id FROM folders WHERE client_id = ? AND parent_id IS NULL ORDER BY id ASC LIMIT 1",
                            {DbParam::from_int(cid)});
    if (!roots.empty()) fid = roots[0]["id"].as_int(0);
  }
  exec_sql("UPDATE documents SET is_deleted = 0, deleted_at = '', deleted_ts = 0, deleted_by = '', folder_id = ? WHERE id = ?",
           {fid > 0 ? DbParam::from_int(fid) : DbParam::null(), DbParam::from_int(doc_id)});
  log_action(actor_username, "استعادة مستند من سلة المهملات", rows[0]["doc_title"].as_string());
  bump_sync();
  return make_ok();
}

JsonValue DbEngine::purge_document_forever(int64_t doc_id, const std::string& actor_username) {
  if (!is_admin_user(actor_username)) {
    return make_error("الحذف النهائي من سلة المهملات متاح للمدير العام فقط.");
  }
  std::string abs = resolve_doc_abs_path(doc_id);
  exec_sql("DELETE FROM documents WHERE id = ?", {DbParam::from_int(doc_id)});
  if (!abs.empty()) {
    std::error_code ec;
    fs::remove(u8p(abs), ec);
  }
  log_action(actor_username, "حذف مستند نهائيًا", "doc_id=" + std::to_string(doc_id));
  bump_sync();
  return make_ok();
}

JsonValue DbEngine::empty_trash(const std::string& actor_username) {
  if (!is_admin_user(actor_username)) {
    return make_error("إفراغ سلة المهملات متاح للمدير العام فقط.");
  }
  auto items = query_rows("SELECT id FROM documents WHERE COALESCE(is_deleted, 0) = 1");
  int deleted_count = 0;
  for (const auto& it : items) {
    int64_t did = it.at("id").as_int(0);
    std::string abs = resolve_doc_abs_path(did);
    if (exec_sql("DELETE FROM documents WHERE id = ?", {DbParam::from_int(did)})) {
      if (!abs.empty()) {
        std::error_code ec;
        fs::remove(u8p(abs), ec);
      }
      ++deleted_count;
    }
  }
  log_action(actor_username, "إفراغ سلة المهملات", "تم حذف " + std::to_string(deleted_count) + " مستند نهائيًا");
  bump_sync();
  JsonValue res = make_ok();
  res["purged"] = static_cast<int64_t>(deleted_count);
  return res;
}

JsonValue DbEngine::search_documents(const std::string& query, const std::string& actor_username) {
  auto urows = query_rows("SELECT id, role, client_scope FROM users WHERE username = ?", {DbParam::from_text(actor_username)});
  bool restricted = (!urows.empty() && urows[0]["role"].as_string() != "admin" && urows[0]["client_scope"].as_string() == "selected");
  int64_t uid = urows.empty() ? 0 : urows[0]["id"].as_int(0);

  std::string q = "%" + to_lower_ascii(trim_str(query)) + "%";
  std::string sql =
    "SELECT d.id, d.client_id, c.client_name, c.file_number, d.doc_title, d.doc_year, COALESCE(d.doc_date, '') AS doc_date, d.file_path, d.uploaded_at, d.folder_id "
    "FROM documents d JOIN clients c ON c.id = d.client_id "
    "LEFT JOIN document_text_index idx ON idx.doc_id = d.id "
    "WHERE COALESCE(d.is_deleted, 0) = 0 "
    "AND (LOWER(d.doc_title) LIKE ? OR LOWER(d.file_path) LIKE ? OR LOWER(c.client_name) LIKE ? OR LOWER(COALESCE(idx.normalized_text,'')) LIKE ?) ";
  std::vector<DbParam> params = {DbParam::from_text(q), DbParam::from_text(q), DbParam::from_text(q), DbParam::from_text(q)};
  if (restricted) {
    sql += "AND d.client_id IN (SELECT client_id FROM user_clients WHERE user_id = ?) ";
    params.push_back(DbParam::from_int(uid));
    const std::set<int64_t> denied_folders = denied_folder_ids(actor_username);
    if (!denied_folders.empty()) {
      sql += "AND (d.folder_id IS NULL OR d.folder_id NOT IN (" + int_list_sql(denied_folders) + ")) ";
    }
    const std::set<int64_t> denied_files = denied_file_ids(actor_username);
    if (!denied_files.empty()) {
      std::set<int64_t> primary_denied_clients;
      for (const auto& pf : query_rows("SELECT id, client_id FROM client_files WHERE is_primary = 1")) {
        if (denied_files.count(pf.at("id").as_int(0))) {
          primary_denied_clients.insert(pf.at("client_id").as_int(0));
        }
      }
      if (!primary_denied_clients.empty()) {
        sql += "AND (d.folder_id IS NOT NULL OR d.client_id NOT IN (" + int_list_sql(primary_denied_clients) + ")) ";
      }
    }
  }
  sql += "ORDER BY d.id DESC LIMIT 120";
  auto rows = query_rows(sql, params);
  JsonValue arr = JsonValue::array();
  for (auto& r : rows) arr.as_array_mut().push_back(JsonValue(r));
  JsonValue res = make_ok();
  res["results"] = arr;
  return res;
}

std::string DbEngine::resolve_doc_abs_path(int64_t doc_id) {
  auto rows = query_rows("SELECT file_path FROM documents WHERE id = ?", {DbParam::from_int(doc_id)});
  if (rows.empty()) return "";
  fs::path fp = u8p(rows[0]["file_path"].as_string());
  std::error_code ec;
  if (fp.is_absolute() && fs::exists(fp, ec)) return p8(fp);
  fs::path c1 = u8p(data_dir_) / fp;
  if (fs::exists(c1, ec)) return p8(c1);
  fs::path c2 = u8p(archive_dir_) / fp;
  if (fs::exists(c2, ec)) return p8(c2);
  return p8(c1);
}

bool DbEngine::can_actor_access_doc(int64_t doc_id, const std::string& actor_username) {
  std::string actor = trim_str(actor_username);
  if (actor.empty()) return true;
  auto urows = query_rows("SELECT id, role, client_scope FROM users WHERE username = ?", {DbParam::from_text(actor)});
  if (urows.empty()) return false;
  if (urows[0]["role"].as_string() == "admin" || urows[0]["client_scope"].as_string() != "selected") return true;
  int64_t uid = urows[0]["id"].as_int(0);

  auto drows = query_rows("SELECT client_id, COALESCE(folder_id, 0) AS folder_id FROM documents WHERE id = ?", {DbParam::from_int(doc_id)});
  if (drows.empty()) return false;
  int64_t cid = drows[0]["client_id"].as_int(0);
  int64_t fid = drows[0]["folder_id"].as_int(0);

  auto uc = query_rows("SELECT 1 FROM user_clients WHERE user_id = ? AND client_id = ?", {DbParam::from_int(uid), DbParam::from_int(cid)});
  if (uc.empty()) return false;

  const std::set<int64_t> denied_folders = denied_folder_ids(actor);
  if (fid > 0 && denied_folders.count(fid)) return false;
  if (fid <= 0) {
    const std::set<int64_t> denied_files = denied_file_ids(actor);
    if (!denied_files.empty()) {
      auto pf = query_rows("SELECT id FROM client_files WHERE client_id = ? AND is_primary = 1", {DbParam::from_int(cid)});
      if (!pf.empty() && denied_files.count(pf[0]["id"].as_int(0))) return false;
    }
  }
  return true;
}

JsonValue DbEngine::list_client_portals(int64_t client_id, const std::string& actor_username) {
  if (!trim_str(actor_username).empty() && !has_user_permission(actor_username, "can_view_portals")) {
    return make_error("ليست لديك صلاحية الاطلاع على بيانات المنظومة الإلكترونية.");
  }
  auto rows = query_rows("SELECT * FROM client_portals WHERE client_id = ?", {DbParam::from_int(client_id)});
  JsonValue arr = JsonValue::array();
  for (auto& r : rows) arr.as_array_mut().push_back(JsonValue(r));
  JsonValue res = make_ok();
  res["portals"] = arr;
  return res;
}

JsonValue DbEngine::save_client_portal(int64_t client_id, const JsonValue& payload, const std::string& actor_username) {
  std::string key = trim_str(payload.get("portal_key").as_string());
  if (key.empty()) return make_error("حدد المنظومة.");
  exec_sql(
    "INSERT INTO client_portals (client_id, portal_key, portal_user, portal_password, gmail_email, gmail_password, notes, updated_at) "
    "VALUES (?, ?, ?, ?, ?, ?, ?, CURRENT_TIMESTAMP) "
    "ON CONFLICT(client_id, portal_key) DO UPDATE SET portal_user=excluded.portal_user, portal_password=excluded.portal_password, "
    "gmail_email=excluded.gmail_email, gmail_password=excluded.gmail_password, notes=excluded.notes, updated_at=CURRENT_TIMESTAMP",
    {DbParam::from_int(client_id), DbParam::from_text(key),
     DbParam::from_text(trim_str(payload.get("portal_user").as_string())),
     DbParam::from_text(payload.get("portal_password").as_string()),
     DbParam::from_text(trim_str(payload.get("gmail_email").as_string())),
     DbParam::from_text(payload.get("gmail_password").as_string()),
     DbParam::from_text(trim_str(payload.get("notes").as_string()))});
  log_action(actor_username, "حفظ بيانات بوابة", key);
  bump_sync();
  return make_ok();
}

namespace {
bool is_valid_report_category(const std::string& cat) {
  return cat == "tax" || cat == "register" || cat == "chamber" || cat == "insurance" || cat == "inventory";
}
} // namespace

JsonValue DbEngine::list_client_reports(int64_t client_id, const std::string& category, const std::string& actor_username) {
  if (!trim_str(actor_username).empty() && !has_user_permission(actor_username, "can_view_reports")) {
    return make_error("ليست لديك صلاحية الاطلاع على تقارير العميل.");
  }
  if (client_id <= 0) return make_error("العميل غير محدد.");
  std::string clean_cat = trim_str(category);

  std::string sql =
    "SELECT id, client_id, category, report_title, report_body, created_by, created_at, updated_by, updated_at "
    "FROM client_reports WHERE client_id = ? ";
  std::vector<DbParam> params{DbParam::from_int(client_id)};
  if (!clean_cat.empty()) {
    sql += "AND category = ? ";
    params.push_back(DbParam::from_text(clean_cat));
  }
  sql += "ORDER BY created_at DESC, id DESC";

  auto rows = query_rows(sql, params);
  JsonValue arr = JsonValue::array();
  for (auto& r : rows) arr.as_array_mut().push_back(JsonValue(r));

  // Build per-category summary for the overview cards
  auto all_rows = clean_cat.empty()
    ? rows
    : query_rows("SELECT id, client_id, category, report_title, report_body, created_by, created_at, updated_by, updated_at "
                 "FROM client_reports WHERE client_id = ? ORDER BY created_at DESC, id DESC",
                 {DbParam::from_int(client_id)});

  JsonValue summary = JsonValue::object();
  const char* cats[] = {"tax", "register", "chamber", "insurance", "inventory"};
  for (const char* ck : cats) {
    JsonValue s = JsonValue::object();
    s["count"] = static_cast<int64_t>(0);
    s["latest_created_by"] = "";
    s["latest_created_at"] = "";
    s["latest_title"] = "";
    s["latest_preview"] = "";
    summary[ck] = s;
  }
  for (const auto& r : all_rows) {
    std::string ck = r.at("category").as_string();
    if (!is_valid_report_category(ck)) continue;
    JsonValue& s = summary[ck];
    int64_t cur_cnt = s.get("count").as_int(0);
    if (cur_cnt == 0) {
      s["latest_created_by"] = r.at("created_by").as_string();
      s["latest_created_at"] = r.at("created_at").as_string();
      s["latest_title"] = r.at("report_title").as_string();
      std::string body = trim_str(r.at("report_body").as_string());
      s["latest_preview"] = body.size() > 140 ? body.substr(0, 140) : body;
    }
    s["count"] = cur_cnt + 1;
  }

  JsonValue res = make_ok();
  res["reports"] = arr;
  res["summary"] = summary;
  return res;
}

JsonValue DbEngine::add_client_report(int64_t client_id, const JsonValue& payload, const std::string& actor_username) {
  if (client_id <= 0) return make_error("العميل غير محدد.");
  std::string cat = trim_str(payload.get("category").as_string());
  if (!is_valid_report_category(cat)) return make_error("نوع التقرير غير صالح.");
  std::string title = trim_str(payload.get("report_title").as_string());
  std::string body = trim_str(payload.get("report_body").as_string());
  if (body.empty()) return make_error("اكتب تفاصيل ما حدث في التقرير قبل الحفظ.");

  std::string creator = trim_str(actor_username);
  if (creator.empty()) creator = "system";
  std::string ts = now_iso();

  std::string err;
  int64_t rid = insert_returning_id(
    "INSERT INTO client_reports (client_id, category, report_title, report_body, created_by, created_at) "
    "VALUES (?, ?, ?, ?, ?, ?)",
    {DbParam::from_int(client_id), DbParam::from_text(cat), DbParam::from_text(title),
     DbParam::from_text(body), DbParam::from_text(creator), DbParam::from_text(ts)},
    &err);
  if (rid <= 0) return make_error(err.empty() ? "تعذر حفظ التقرير." : err);

  log_action(creator, "إضافة تقرير عميل", cat + " (ID=" + std::to_string(rid) + ")");
  bump_sync();

  JsonValue res = make_ok();
  res["report_id"] = rid;
  res["created_by"] = creator;
  res["created_at"] = ts;
  return res;
}

JsonValue DbEngine::update_client_report(int64_t report_id, const JsonValue& payload, const std::string& actor_username) {
  if (report_id <= 0) return make_error("التقرير غير محدد.");
  auto existing = query_rows("SELECT id, created_by FROM client_reports WHERE id = ?", {DbParam::from_int(report_id)});
  if (existing.empty()) return make_error("التقرير غير موجود.");
  if (!is_admin_user(actor_username) &&
      existing[0]["created_by"].as_string() != trim_str(actor_username)) {
    return make_error("تعديل التقرير متاح فقط للمستخدم الذي أضافه أو للمدير العام.");
  }

  std::string title = trim_str(payload.get("report_title").as_string());
  std::string body = trim_str(payload.get("report_body").as_string());
  if (body.empty()) return make_error("محتوى التقرير لا يمكن أن يكون فارغًا.");

  std::string editor = trim_str(actor_username);
  if (editor.empty()) editor = "system";
  std::string ts = now_iso();
  exec_sql("UPDATE client_reports SET report_title = ?, report_body = ?, updated_by = ?, updated_at = ? WHERE id = ?",
           {DbParam::from_text(title), DbParam::from_text(body), DbParam::from_text(editor),
            DbParam::from_text(ts), DbParam::from_int(report_id)});
  log_action(editor, "تعديل تقرير عميل", "ID=" + std::to_string(report_id));
  bump_sync();
  return make_ok();
}

JsonValue DbEngine::delete_client_report(int64_t report_id, const std::string& actor_username) {
  if (report_id <= 0) return make_error("التقرير غير محدد.");
  if (!has_user_permission(actor_username, "can_delete")) {
    return make_error("ليست لديك صلاحية حذف التقارير.");
  }
  exec_sql("DELETE FROM client_reports WHERE id = ?", {DbParam::from_int(report_id)});
  log_action(actor_username, "حذف تقرير عميل", "ID=" + std::to_string(report_id));
  bump_sync();
  return make_ok();
}

JsonValue DbEngine::list_reminders(int64_t client_id) {
  auto rows = query_rows("SELECT * FROM reminders WHERE client_id = ? ORDER BY done ASC, due_date ASC",
                         {DbParam::from_int(client_id)});
  JsonValue arr = JsonValue::array();
  for (auto& r : rows) arr.as_array_mut().push_back(JsonValue(r));
  JsonValue res = make_ok();
  res["reminders"] = arr;
  return res;
}

JsonValue DbEngine::list_upcoming_reminders(const std::string& actor_username) {
  auto urows = query_rows("SELECT id, role, client_scope FROM users WHERE username = ?", {DbParam::from_text(actor_username)});
  bool restricted = (!urows.empty() && urows[0]["role"].as_string() != "admin" && urows[0]["client_scope"].as_string() == "selected");
  int64_t uid = urows.empty() ? 0 : urows[0]["id"].as_int(0);

  std::string sql =
    "SELECT r.id, r.client_id, c.client_name, r.title, r.due_date, r.done "
    "FROM reminders r JOIN clients c ON c.id = r.client_id "
    "WHERE r.done = 0 ";
  std::vector<DbParam> params;
  if (restricted) {
    sql += "AND r.client_id IN (SELECT client_id FROM user_clients WHERE user_id = ?) ";
    params.push_back(DbParam::from_int(uid));
  }
  sql += "ORDER BY r.due_date ASC LIMIT 50";
  auto rows = query_rows(sql, params);
  JsonValue arr = JsonValue::array();
  for (auto& r : rows) arr.as_array_mut().push_back(JsonValue(r));
  JsonValue res = make_ok();
  res["reminders"] = arr;
  return res;
}

JsonValue DbEngine::add_reminder(int64_t client_id, const std::string& title, const std::string& due_date, const std::string& actor_username) {
  if (trim_str(title).empty() || trim_str(due_date).empty()) return make_error("أدخل عنوان التنبيه وتاريخ الاستحقاق.");
  insert_returning_id("INSERT INTO reminders (client_id, title, due_date, done) VALUES (?, ?, ?, 0)",
                      {DbParam::from_int(client_id), DbParam::from_text(trim_str(title)), DbParam::from_text(trim_str(due_date))});
  log_action(actor_username, "إضافة تنبيه استحقاق", title);
  bump_sync();
  return make_ok();
}

JsonValue DbEngine::toggle_reminder(int64_t reminder_id, bool done, const std::string& actor_username) {
  exec_sql("UPDATE reminders SET done = ? WHERE id = ?",
           {DbParam::from_int(done ? 1 : 0), DbParam::from_int(reminder_id)});
  log_action(actor_username, done ? "إنهاء تنبيه" : "إعادة فتح تنبيه", "ID=" + std::to_string(reminder_id));
  bump_sync();
  return make_ok();
}

JsonValue DbEngine::delete_reminder(int64_t reminder_id, const std::string& actor_username) {
  exec_sql("DELETE FROM reminders WHERE id = ?", {DbParam::from_int(reminder_id)});
  log_action(actor_username, "حذف تنبيه", "ID=" + std::to_string(reminder_id));
  bump_sync();
  return make_ok();
}

JsonValue DbEngine::list_users() {
  std::string q_err;
  auto rows = query_rows(
    "SELECT u.id, u.username, u.role, u.can_add, u.can_edit, u.can_delete, u.can_upload, u.client_scope, u.is_active, "
    "COALESCE(u.can_view_phone, 1) AS can_view_phone, "
    "COALESCE(u.can_view_national_id, 1) AS can_view_national_id, "
    "COALESCE(u.can_view_tax_number, 1) AS can_view_tax_number, "
    "COALESCE(u.can_view_commercial_register, 1) AS can_view_commercial_register, "
    "COALESCE(u.can_view_address, 1) AS can_view_address, "
    "COALESCE(u.can_view_tax_office, 1) AS can_view_tax_office, "
    "COALESCE(u.can_view_portals, 1) AS can_view_portals, "
    "COALESCE(u.can_view_reports, 1) AS can_view_reports, "
    "COALESCE(u.email, '') AS email, u.avatar_b64, "
    "COALESCE(p.is_online, 0) AS is_online, COALESCE(p.last_seen_ts, 0) AS last_seen_ts, COALESCE(p.device_name, '') AS device_name "
    "FROM users u LEFT JOIN user_presence p ON p.username = u.username ORDER BY u.id ASC", {}, &q_err);
  if (!q_err.empty()) return make_error("تعذر قراءة قائمة المستخدمين: " + q_err);
  auto uc_rows = query_rows("SELECT user_id, client_id FROM user_clients", {}, &q_err);
  if (!q_err.empty()) return make_error("تعذر قراءة صلاحيات العملاء: " + q_err);
  auto ucf_rows = query_rows("SELECT user_id, file_id FROM user_client_files", {}, &q_err);
  if (!q_err.empty()) return make_error("تعذر قراءة صلاحيات الملفات: " + q_err);
  int64_t now_ts = epoch_seconds();
  JsonValue arr = JsonValue::array();
  for (auto& r : rows) {
    int64_t uid = r["id"].as_int(0);
    bool online = (r["is_online"].as_int(0) != 0) && ((now_ts - static_cast<int64_t>(r["last_seen_ts"].as_double(0))) <= 120);
    r["online_now"] = online;
    r["role_label"] = role_label_ar(r["role"].as_string());
    JsonValue allowed = JsonValue::array();
    for (const auto& uc : uc_rows) {
      if (uc.at("user_id").as_int(0) == uid) {
        allowed.as_array_mut().push_back(uc.at("client_id"));
      }
    }
    r["allowed_client_ids"] = allowed;
    JsonValue allowed_files = JsonValue::array();
    for (const auto& uf : ucf_rows) {
      if (uf.at("user_id").as_int(0) == uid) allowed_files.as_array_mut().push_back(uf.at("file_id"));
    }
    r["allowed_file_ids"] = allowed_files;
    arr.as_array_mut().push_back(JsonValue(r));
  }
  JsonValue res = make_ok();
  res["users"] = arr;
  return res;
}

JsonValue DbEngine::add_user(const JsonValue& payload, const std::string& actor_username) {
  invalidate_scope_cache();
  std::string u = trim_str(payload.get("username").as_string());
  std::string pw = payload.get("password").as_string();
  std::string role = trim_str(payload.get("role").as_string());
  if (role.empty()) role = "user";
  if (u.size() < 4 || pw.size() < 4) return make_error("اسم المستخدم وكلمة المرور لازم يكونوا 4 حروف على الأقل.");
  auto dup = query_rows("SELECT id FROM users WHERE username = ?", {DbParam::from_text(u)});
  if (!dup.empty()) return make_error("اسم المستخدم موجود بالفعل.");

  bool is_adm = (role == "admin");
  bool is_mgr = (role == "manager");
  bool ca = is_adm ? true : payload.get("can_add").as_bool(is_mgr);
  bool ce = is_adm ? true : payload.get("can_edit").as_bool(is_mgr);
  bool cd = is_adm ? true : payload.get("can_delete").as_bool(false);
  bool cu = is_adm ? true : payload.get("can_upload").as_bool(true);
  bool vp_phone = is_adm ? true : payload.get("can_view_phone").as_bool(true);
  bool vp_nid = is_adm ? true : payload.get("can_view_national_id").as_bool(true);
  bool vp_tax = is_adm ? true : payload.get("can_view_tax_number").as_bool(true);
  bool vp_comm = is_adm ? true : payload.get("can_view_commercial_register").as_bool(true);
  bool vp_addr = is_adm ? true : payload.get("can_view_address").as_bool(true);
  bool vp_off = is_adm ? true : payload.get("can_view_tax_office").as_bool(true);
  bool vp_port = is_adm ? true : payload.get("can_view_portals").as_bool(true);
  bool vp_rep = is_adm ? true : payload.get("can_view_reports").as_bool(true);
  std::string scope = is_adm ? "all" : (payload.get("client_scope").as_string() == "selected" ? "selected" : "all");

  std::string user_email = trim_str(payload.get("email").as_string());
  if (user_email.empty()) return make_error("البريد الإلكتروني للمستخدم مطلوب.");
  if (user_email.find('@') == std::string::npos || user_email.find('.', user_email.find('@')) == std::string::npos ||
      user_email.find(' ') != std::string::npos) {
    return make_error("صيغة البريد الإلكتروني غير صحيحة.");
  }

  std::set<int64_t> allowed_cids;
  std::set<int64_t> allowed_fids;
  std::unordered_map<int64_t, int64_t> file_to_client;
  bool ucf_has_client_id = false;
  if (scope == "selected") {
    for (const auto& cid : payload.get("allowed_client_ids").as_array()) {
      int64_t cval = cid.as_int(0);
      if (cval > 0) allowed_cids.insert(cval);
    }
    if (allowed_cids.empty()) return make_error("اختر عميلًا واحدًا على الأقل أو غيّر النطاق إلى جميع العملاء.");
    std::string q_err;
    auto all_cf = query_rows("SELECT id, client_id FROM client_files", {}, &q_err);
    if (!q_err.empty()) return make_error("تعذر التحقق من ملفات العملاء: " + q_err);
    std::set<int64_t> clients_with_files;
    for (const auto& row : all_cf) {
      int64_t fid = row.at("id").as_int(0);
      int64_t cid = row.at("client_id").as_int(0);
      file_to_client[fid] = cid;
      clients_with_files.insert(cid);
    }
    std::set<int64_t> clients_covered;
    for (const auto& fid_val : payload.get("allowed_file_ids").as_array()) {
      int64_t fval = fid_val.as_int(0);
      auto it = file_to_client.find(fval);
      if (it != file_to_client.end() && allowed_cids.count(it->second)) {
        allowed_fids.insert(fval);
        clients_covered.insert(it->second);
      }
    }
    for (int64_t cid : allowed_cids) {
      if (clients_with_files.count(cid) && !clients_covered.count(cid)) {
        return make_error("يجب تحديد ملف واحد على الأقل لكل عميل مختار.");
      }
    }
    std::string c_err;
    if (is_pg()) {
      auto ucf_cols = query_rows(
        "SELECT attname FROM pg_attribute WHERE attrelid = to_regclass('user_client_files') "
        "AND attname = 'client_id' AND NOT attisdropped",
        {}, &c_err);
      ucf_has_client_id = c_err.empty() && !ucf_cols.empty();
    } else {
      auto ucf_cols = query_rows("PRAGMA table_info(user_client_files)", {}, &c_err);
      if (c_err.empty()) {
        for (const auto& cr : ucf_cols) {
          if (cr.at("name").as_string() == "client_id") {
            ucf_has_client_id = true;
            break;
          }
        }
      }
    }
  }

  std::string tx_err;
  bool in_tx = begin_tx();
  int64_t uid = insert_returning_id(
    "INSERT INTO users (username, password_hash, role, can_add, can_edit, can_delete, can_upload, client_scope, is_active, "
    "can_view_phone, can_view_national_id, can_view_tax_number, can_view_commercial_register, can_view_address, can_view_tax_office, can_view_portals, can_view_reports, avatar_b64, email) "
    "VALUES (?, ?, ?, ?, ?, ?, ?, ?, 1, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
    {DbParam::from_text(u), DbParam::from_text(crypto::hash_password(pw)), DbParam::from_text(role),
     DbParam::from_int(ca ? 1 : 0), DbParam::from_int(ce ? 1 : 0), DbParam::from_int(cd ? 1 : 0), DbParam::from_int(cu ? 1 : 0),
     DbParam::from_text(scope),
     DbParam::from_int(vp_phone ? 1 : 0), DbParam::from_int(vp_nid ? 1 : 0), DbParam::from_int(vp_tax ? 1 : 0),
     DbParam::from_int(vp_comm ? 1 : 0), DbParam::from_int(vp_addr ? 1 : 0), DbParam::from_int(vp_off ? 1 : 0),
     DbParam::from_int(vp_port ? 1 : 0), DbParam::from_int(vp_rep ? 1 : 0),
     DbParam::from_text(payload.get("avatar_b64").as_string()), DbParam::from_text(user_email)},
    &tx_err);
  if (uid <= 0) {
    if (in_tx) rollback_tx();
    return make_error(tx_err.empty() ? "تعذر إضافة المستخدم." : ("تعذر إضافة المستخدم: " + tx_err));
  }

  if (scope == "selected") {
    for (int64_t cval : allowed_cids) {
      if (!exec_sql("INSERT INTO user_clients (user_id, client_id) VALUES (?, ?) ON CONFLICT DO NOTHING",
                    {DbParam::from_int(uid), DbParam::from_int(cval)}, &tx_err)) {
        if (in_tx) rollback_tx();
        return make_error("تعذر حفظ صلاحيات العملاء: " + tx_err);
      }
    }
    for (int64_t fval : allowed_fids) {
      if (ucf_has_client_id) {
        auto it = file_to_client.find(fval);
        int64_t cval = (it != file_to_client.end()) ? it->second : 0;
        if (cval <= 0) {
          if (in_tx) rollback_tx();
          return make_error("تعذر تحديد العميل المرتبط بالملف رقم " + std::to_string(fval) + ".");
        }
        if (!exec_sql("INSERT INTO user_client_files (user_id, client_id, file_id) VALUES (?, ?, ?) ON CONFLICT DO NOTHING",
                      {DbParam::from_int(uid), DbParam::from_int(cval), DbParam::from_int(fval)}, &tx_err)) {
          if (in_tx) rollback_tx();
          return make_error("تعذر حفظ صلاحيات الملفات: " + tx_err);
        }
      } else {
        if (!exec_sql("INSERT INTO user_client_files (user_id, file_id) VALUES (?, ?) ON CONFLICT DO NOTHING",
                      {DbParam::from_int(uid), DbParam::from_int(fval)}, &tx_err)) {
          if (in_tx) rollback_tx();
          return make_error("تعذر حفظ صلاحيات الملفات: " + tx_err);
        }
      }
    }
  }
  if (in_tx) commit_tx();
  invalidate_scope_cache();

  JsonValue res = make_ok();
  if (scope == "selected") {
    std::string v_err;
    JsonValue saved_f = JsonValue::array();
    auto vrows = query_rows("SELECT file_id FROM user_client_files WHERE user_id = ? ORDER BY file_id ASC",
                            {DbParam::from_int(uid)}, &v_err);
    if (!v_err.empty()) return make_error("تعذر التحقق من حفظ صلاحيات الملفات: " + v_err);
    for (const auto& r : vrows) saved_f.as_array_mut().push_back(r.at("file_id"));
    res["saved_file_ids"] = saved_f;
  }
  log_action(actor_username, "إضافة مستخدم", u + " (" + role_label_ar(role) + ")");
  bump_sync();
  return res;
}

JsonValue DbEngine::update_user(int64_t user_id, const JsonValue& payload, const std::string& actor_username) {
  invalidate_scope_cache();
  std::string role = trim_str(payload.get("role").as_string());
  if (role.empty()) role = "user";
  bool is_adm = (role == "admin");
  bool is_mgr = (role == "manager");
  bool ca = is_adm ? true : payload.get("can_add").as_bool(is_mgr);
  bool ce = is_adm ? true : payload.get("can_edit").as_bool(is_mgr);
  bool cd = is_adm ? true : payload.get("can_delete").as_bool(false);
  bool cu = is_adm ? true : payload.get("can_upload").as_bool(true);
  bool vp_phone = is_adm ? true : payload.get("can_view_phone").as_bool(true);
  bool vp_nid = is_adm ? true : payload.get("can_view_national_id").as_bool(true);
  bool vp_tax = is_adm ? true : payload.get("can_view_tax_number").as_bool(true);
  bool vp_comm = is_adm ? true : payload.get("can_view_commercial_register").as_bool(true);
  bool vp_addr = is_adm ? true : payload.get("can_view_address").as_bool(true);
  bool vp_off = is_adm ? true : payload.get("can_view_tax_office").as_bool(true);
  bool vp_port = is_adm ? true : payload.get("can_view_portals").as_bool(true);
  bool vp_rep = is_adm ? true : payload.get("can_view_reports").as_bool(true);
  std::string scope = is_adm ? "all" : (payload.get("client_scope").as_string() == "selected" ? "selected" : "all");

  std::string new_pw = payload.get("password").as_string();
  if (!new_pw.empty() && new_pw.size() < 4) {
    return make_error("كلمة المرور يجب أن تكون 4 حروف على الأقل.");
  }
  bool has_email = payload.contains("email");
  std::string em = has_email ? trim_str(payload.get("email").as_string()) : "";
  if (has_email && !em.empty() && (em.find('@') == std::string::npos || em.find('.', em.find('@')) == std::string::npos || em.find(' ') != std::string::npos)) {
    return make_error("صيغة البريد الإلكتروني غير صحيحة.");
  }

  bool update_scope_lists = (scope == "selected" || payload.contains("allowed_client_ids") || payload.contains("allowed_file_ids") || scope == "all");
  std::set<int64_t> allowed_cids;
  std::set<int64_t> allowed_fids;
  std::unordered_map<int64_t, int64_t> file_to_client;
  bool ucf_has_client_id = false;
  if (scope == "selected") {
    for (const auto& cid : payload.get("allowed_client_ids").as_array()) {
      int64_t cval = cid.as_int(0);
      if (cval > 0) allowed_cids.insert(cval);
    }
    if (allowed_cids.empty()) return make_error("اختر عميلًا واحدًا على الأقل أو غيّر النطاق إلى جميع العملاء.");
    std::string q_err;
    auto all_cf = query_rows("SELECT id, client_id FROM client_files", {}, &q_err);
    if (!q_err.empty()) return make_error("تعذر التحقق من ملفات العملاء: " + q_err);
    std::set<int64_t> clients_with_files;
    for (const auto& row : all_cf) {
      int64_t fid = row.at("id").as_int(0);
      int64_t cid = row.at("client_id").as_int(0);
      file_to_client[fid] = cid;
      clients_with_files.insert(cid);
    }
    std::set<int64_t> clients_covered;
    for (const auto& fid_val : payload.get("allowed_file_ids").as_array()) {
      int64_t fval = fid_val.as_int(0);
      auto it = file_to_client.find(fval);
      if (it != file_to_client.end() && allowed_cids.count(it->second)) {
        allowed_fids.insert(fval);
        clients_covered.insert(it->second);
      }
    }
    for (int64_t cid : allowed_cids) {
      if (clients_with_files.count(cid) && !clients_covered.count(cid)) {
        return make_error("يجب تحديد ملف واحد على الأقل لكل عميل مختار.");
      }
    }
    std::string c_err;
    if (is_pg()) {
      auto ucf_cols = query_rows(
        "SELECT attname FROM pg_attribute WHERE attrelid = to_regclass('user_client_files') "
        "AND attname = 'client_id' AND NOT attisdropped",
        {}, &c_err);
      ucf_has_client_id = c_err.empty() && !ucf_cols.empty();
    } else {
      auto ucf_cols = query_rows("PRAGMA table_info(user_client_files)", {}, &c_err);
      if (c_err.empty()) {
        for (const auto& cr : ucf_cols) {
          if (cr.at("name").as_string() == "client_id") {
            ucf_has_client_id = true;
            break;
          }
        }
      }
    }
  }

  std::string tx_err;
  bool in_tx = begin_tx();
  if (!exec_sql(
        "UPDATE users SET role=?, can_add=?, can_edit=?, can_delete=?, can_upload=?, client_scope=?, "
        "can_view_phone=?, can_view_national_id=?, can_view_tax_number=?, can_view_commercial_register=?, "
        "can_view_address=?, can_view_tax_office=?, can_view_portals=?, can_view_reports=? WHERE id=?",
        {DbParam::from_text(role), DbParam::from_int(ca ? 1 : 0), DbParam::from_int(ce ? 1 : 0),
         DbParam::from_int(cd ? 1 : 0), DbParam::from_int(cu ? 1 : 0), DbParam::from_text(scope),
         DbParam::from_int(vp_phone ? 1 : 0), DbParam::from_int(vp_nid ? 1 : 0), DbParam::from_int(vp_tax ? 1 : 0),
         DbParam::from_int(vp_comm ? 1 : 0), DbParam::from_int(vp_addr ? 1 : 0), DbParam::from_int(vp_off ? 1 : 0),
         DbParam::from_int(vp_port ? 1 : 0), DbParam::from_int(vp_rep ? 1 : 0),
         DbParam::from_int(user_id)},
        &tx_err)) {
    if (in_tx) rollback_tx();
    return make_error("تعذر تحديث بيانات المستخدم: " + tx_err);
  }

  if (update_scope_lists) {
    if (!exec_sql("DELETE FROM user_clients WHERE user_id = ?", {DbParam::from_int(user_id)}, &tx_err)) {
      if (in_tx) rollback_tx();
      return make_error("تعذر تحديث صلاحيات العملاء: " + tx_err);
    }
    if (!exec_sql("DELETE FROM user_client_files WHERE user_id = ?", {DbParam::from_int(user_id)}, &tx_err)) {
      if (in_tx) rollback_tx();
      return make_error("تعذر تحديث صلاحيات الملفات: " + tx_err);
    }
    if (scope == "selected") {
      for (int64_t cval : allowed_cids) {
        if (!exec_sql("INSERT INTO user_clients (user_id, client_id) VALUES (?, ?) ON CONFLICT DO NOTHING",
                      {DbParam::from_int(user_id), DbParam::from_int(cval)}, &tx_err)) {
          if (in_tx) rollback_tx();
          return make_error("تعذر حفظ صلاحيات العملاء: " + tx_err);
        }
      }
      for (int64_t fval : allowed_fids) {
        if (ucf_has_client_id) {
          auto it = file_to_client.find(fval);
          int64_t cval = (it != file_to_client.end()) ? it->second : 0;
          if (cval <= 0) {
            if (in_tx) rollback_tx();
            return make_error("تعذر تحديد العميل المرتبط بالملف رقم " + std::to_string(fval) + ".");
          }
          if (!exec_sql("INSERT INTO user_client_files (user_id, client_id, file_id) VALUES (?, ?, ?) ON CONFLICT DO NOTHING",
                        {DbParam::from_int(user_id), DbParam::from_int(cval), DbParam::from_int(fval)}, &tx_err)) {
            if (in_tx) rollback_tx();
            return make_error("تعذر حفظ صلاحيات الملفات: " + tx_err);
          }
        } else {
          if (!exec_sql("INSERT INTO user_client_files (user_id, file_id) VALUES (?, ?) ON CONFLICT DO NOTHING",
                        {DbParam::from_int(user_id), DbParam::from_int(fval)}, &tx_err)) {
            if (in_tx) rollback_tx();
            return make_error("تعذر حفظ صلاحيات الملفات: " + tx_err);
          }
        }
      }
    }
  }

  if (!new_pw.empty()) {
    if (!exec_sql("UPDATE users SET password_hash = ? WHERE id = ?",
                  {DbParam::from_text(crypto::hash_password(new_pw)), DbParam::from_int(user_id)}, &tx_err)) {
      if (in_tx) rollback_tx();
      return make_error("تعذر تحديث كلمة المرور: " + tx_err);
    }
  }
  if (has_email) {
    if (!exec_sql("UPDATE users SET email = ? WHERE id = ?", {DbParam::from_text(em), DbParam::from_int(user_id)}, &tx_err)) {
      if (in_tx) rollback_tx();
      return make_error("تعذر تحديث البريد الإلكتروني: " + tx_err);
    }
  }
  if (payload.contains("avatar_b64")) {
    if (!exec_sql("UPDATE users SET avatar_b64 = ? WHERE id = ?",
                  {DbParam::from_text(payload.get("avatar_b64").as_string()), DbParam::from_int(user_id)}, &tx_err)) {
      if (in_tx) rollback_tx();
      return make_error("تعذر تحديث الصورة: " + tx_err);
    }
  }
  if (in_tx) commit_tx();
  invalidate_scope_cache();

  JsonValue res = make_ok();
  if (scope == "selected") {
    std::string v_err;
    JsonValue saved_f = JsonValue::array();
    auto vrows = query_rows("SELECT file_id FROM user_client_files WHERE user_id = ? ORDER BY file_id ASC",
                            {DbParam::from_int(user_id)}, &v_err);
    if (!v_err.empty()) return make_error("تعذر التحقق من حفظ صلاحيات الملفات: " + v_err);
    std::set<int64_t> saved_set;
    for (const auto& r : vrows) {
      int64_t fid = r.at("file_id").as_int(0);
      saved_set.insert(fid);
      saved_f.as_array_mut().push_back(r.at("file_id"));
    }
    if (saved_set != allowed_fids) {
      return make_error("لم يتم حفظ صلاحيات الملفات كما هي محددة في قاعدة البيانات. أعد المحاولة وتأكد من صلاحيات حساب PostgreSQL.");
    }
    res["saved_file_ids"] = saved_f;
  }
  log_action(actor_username, "تحديث بيانات مستخدم", "ID=" + std::to_string(user_id));
  bump_sync();
  return res;
}

JsonValue DbEngine::set_user_active(int64_t user_id, bool active, const std::string& actor_username) {
  invalidate_scope_cache();
  exec_sql("UPDATE users SET is_active = ? WHERE id = ?",
           {DbParam::from_int(active ? 1 : 0), DbParam::from_int(user_id)});
  log_action(actor_username, active ? "تفعيل مستخدم" : "إيقاف مستخدم", "ID=" + std::to_string(user_id));
  bump_sync();
  return make_ok();
}

JsonValue DbEngine::delete_user(int64_t user_id, const std::string& actor_username) {
  invalidate_scope_cache();
  exec_sql("DELETE FROM users WHERE id = ?", {DbParam::from_int(user_id)});
  log_action(actor_username, "حذف مستخدم", "ID=" + std::to_string(user_id));
  bump_sync();
  return make_ok();
}

JsonValue DbEngine::list_audit_log(const std::string& filter_user, const std::string& filter_query) {
  std::string sql = "SELECT id, ts, username, action, details FROM audit_log WHERE 1=1 ";
  std::vector<DbParam> params;
  if (!trim_str(filter_user).empty() && filter_user != "all") {
    sql += "AND username = ? ";
    params.push_back(DbParam::from_text(trim_str(filter_user)));
  }
  if (!trim_str(filter_query).empty()) {
    std::string q = "%" + to_lower_ascii(trim_str(filter_query)) + "%";
    sql += "AND (LOWER(action) LIKE ? OR LOWER(details) LIKE ? OR LOWER(username) LIKE ?) ";
    params.push_back(DbParam::from_text(q));
    params.push_back(DbParam::from_text(q));
    params.push_back(DbParam::from_text(q));
  }
  sql += "ORDER BY id DESC LIMIT 250";
  auto rows = query_rows(sql, params);
  JsonValue arr = JsonValue::array();
  for (auto& r : rows) arr.as_array_mut().push_back(JsonValue(r));
  JsonValue res = make_ok();
  res["logs"] = arr;
  return res;
}

JsonValue DbEngine::poll_activity_notifications(int64_t since_id, const std::string& /*actor_username*/) {
  auto rows = query_rows(
    "SELECT id, ts, username, action, details FROM audit_log "
    "WHERE id > ? AND action <> 'تسجيل الدخول' "
    "ORDER BY id ASC LIMIT 40",
    {DbParam::from_int(since_id)});
  int64_t latest = since_id;
  JsonValue arr = JsonValue::array();
  for (auto& r : rows) {
    int64_t rid = r["id"].as_int(0);
    if (rid > latest) latest = rid;
    arr.as_array_mut().push_back(JsonValue(r));
  }
  auto max_aud = query_rows("SELECT COALESCE(MAX(id), 0) AS mid FROM audit_log");
  if (!max_aud.empty()) {
    int64_t mid = max_aud[0]["mid"].as_int(0);
    if (mid > latest) latest = mid;
  }
  JsonValue res = make_ok();
  res["notifications"] = arr;
  res["latest_id"] = latest;
  return res;
}

namespace {
DbParam json_to_db_param(const JsonValue& v) {
  if (v.is_null()) return DbParam::null();
  if (v.is_bool()) return DbParam::from_int(v.as_bool() ? 1 : 0);
  if (v.is_int()) return DbParam::from_int(v.as_int());
  if (v.is_double()) return DbParam::from_double(v.as_double());
  return DbParam::from_text(v.as_string());
}

bool is_safe_sql_ident(const std::string& s) {
  if (s.empty()) return false;
  for (char c : s) {
    if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_') return false;
  }
  return true;
}

std::string normalize_slashes(std::string s) {
  for (char& c : s) {
    if (c == '\\') c = '/';
  }
  return s;
}
} // namespace

JsonValue DbEngine::create_backup(const std::string& dest_file, const std::string& actor_username) {
  auto dump_table = [&](const std::string& sql) {
    auto rows = query_rows(sql);
    JsonValue arr = JsonValue::array();
    for (auto& r : rows) arr.as_array_mut().push_back(JsonValue(r));
    return arr;
  };

  JsonValue tables = JsonValue::object();
  tables["users"] = dump_table("SELECT * FROM users ORDER BY id ASC");
  tables["clients"] = dump_table("SELECT * FROM clients ORDER BY id ASC");
  tables["client_files"] = dump_table("SELECT * FROM client_files ORDER BY id ASC");
  tables["folders"] = dump_table("SELECT * FROM folders ORDER BY COALESCE(parent_id, 0) ASC, id ASC");
  tables["documents"] = dump_table("SELECT * FROM documents ORDER BY id ASC");
  tables["document_text_index"] = dump_table("SELECT * FROM document_text_index ORDER BY doc_id ASC");
  tables["client_portals"] = dump_table("SELECT * FROM client_portals ORDER BY id ASC");
  tables["client_reports"] = dump_table("SELECT * FROM client_reports ORDER BY id ASC");
  tables["reminders"] = dump_table("SELECT * FROM reminders ORDER BY id ASC");
  tables["user_clients"] = dump_table("SELECT * FROM user_clients ORDER BY user_id ASC, client_id ASC");
  tables["user_client_files"] = dump_table("SELECT * FROM user_client_files ORDER BY user_id ASC, file_id ASC");
  tables["custom_client_fields"] = dump_table("SELECT * FROM custom_client_fields ORDER BY id ASC");
  tables["client_custom_values"] = dump_table("SELECT * FROM client_custom_values ORDER BY client_id ASC, field_key ASC");
  tables["audit_log"] = dump_table("SELECT * FROM audit_log ORDER BY id ASC");

  JsonValue db_dump = JsonValue::object();
  db_dump["format"] = "clienix_full_backup_v2";
  db_dump["exported_at"] = now_iso();
  db_dump["version"] = CLIENIX_APP_VERSION;
  db_dump["backend"] = backend_;
  db_dump["tables"] = tables;

  // Support explicit .json output if requested directly
  if (to_lower_ascii(p8(u8p(dest_file).extension())) == ".json") {
    if (!write_text_file_atomic(dest_file, db_dump.dump(2))) {
      return make_error("تعذر حفظ النسخة الاحتياطية.");
    }
    log_action(actor_username, "نسخ احتياطي (JSON)", dest_file);
    return make_ok();
  }

  std::vector<xlsx_compat::ZipStreamSource> file_sources;
  std::unordered_set<std::string> seen_zip_entries;
  JsonValue doc_files_map = JsonValue::object();
  int64_t files_bundled = 0;
  int64_t files_missing = 0;

  std::error_code ec;
  fs::path arch_root = fs::weakly_canonical(u8p(archive_dir_), ec);
  if (ec || arch_root.empty()) { ec.clear(); arch_root = u8p(archive_dir_); }
  fs::path data_root = fs::weakly_canonical(u8p(data_dir_), ec);
  if (ec || data_root.empty()) { ec.clear(); data_root = u8p(data_dir_); }

  const auto& docs_arr = tables.get("documents").as_array();
  for (const auto& d : docs_arr) {
    int64_t did = d.get("id").as_int(0);
    std::string raw_fp = d.get("file_path").as_string();
    fs::path abs_p;
    if (!raw_fp.empty()) {
      fs::path fp = u8p(raw_fp);
      if (fp.is_absolute() && fs::exists(fp, ec)) abs_p = fp;
      else if (fs::exists(u8p(data_dir_) / fp, ec)) abs_p = u8p(data_dir_) / fp;
      else if (fs::exists(u8p(archive_dir_) / fp, ec)) abs_p = u8p(archive_dir_) / fp;
    }

    if (abs_p.empty() || !fs::exists(abs_p, ec) || !fs::is_regular_file(abs_p, ec)) {
      ++files_missing;
      continue;
    }

    fs::path canon_file = fs::weakly_canonical(abs_p, ec);
    if (ec || canon_file.empty()) { ec.clear(); canon_file = abs_p; }

    std::string candidate_entry;
    fs::path rel_arch = fs::relative(canon_file, arch_root, ec);
    std::string rel_arch_str = ec ? "" : normalize_slashes(p8(rel_arch));
    if (!ec && !rel_arch_str.empty() && rel_arch_str.rfind("..", 0) != 0 && rel_arch_str != ".") {
      candidate_entry = "Archive/" + rel_arch_str;
    } else {
      ec.clear();
      fs::path rel_data = fs::relative(canon_file, data_root, ec);
      std::string rel_data_str = ec ? "" : normalize_slashes(p8(rel_data));
      if (!ec && !rel_data_str.empty() && rel_data_str.rfind("..", 0) != 0 && rel_data_str != ".") {
        if (to_lower_ascii(rel_data_str.substr(0, std::min<size_t>(8, rel_data_str.size()))) == "archive/") {
          candidate_entry = "Archive/" + rel_data_str.substr(8);
        } else {
          candidate_entry = "Archive/_data/" + rel_data_str;
        }
      } else {
        candidate_entry = "Archive/_external/" + std::to_string(did) + "_" + sql_compat::safe_fs_name(p8(abs_p.filename()));
      }
    }

    std::string clean_entry;
    if (!xlsx_compat::sanitize_zip_rel_path(candidate_entry, clean_entry)) {
      clean_entry = "Archive/_external/" + std::to_string(did) + "_" + sql_compat::safe_fs_name(p8(abs_p.filename()));
    }
    doc_files_map[std::to_string(did)] = clean_entry;
    if (seen_zip_entries.insert(clean_entry).second) {
      xlsx_compat::ZipStreamSource src;
      src.entry_name = clean_entry;
      src.is_file = true;
      src.disk_path = abs_p;
      file_sources.push_back(std::move(src));
      ++files_bundled;
    }
  }

  // Also include any files inside Archive/ that may not be referenced in documents rows
  if (fs::exists(u8p(archive_dir_), ec)) {
    for (fs::recursive_directory_iterator it(u8p(archive_dir_), fs::directory_options::skip_permission_denied, ec), end;
         it != end && !ec; it.increment(ec)) {
      if (!it->is_regular_file(ec)) continue;
      fs::path rel = fs::relative(it->path(), u8p(archive_dir_), ec);
      if (ec) { ec.clear(); continue; }
      std::string rel_str = normalize_slashes(p8(rel));
      if (rel_str.empty() || rel_str.rfind("..", 0) == 0) continue;
      std::string clean_entry;
      if (!xlsx_compat::sanitize_zip_rel_path("Archive/" + rel_str, clean_entry)) continue;
      if (seen_zip_entries.insert(clean_entry).second) {
        xlsx_compat::ZipStreamSource src;
        src.entry_name = clean_entry;
        src.is_file = true;
        src.disk_path = it->path();
        file_sources.push_back(std::move(src));
        ++files_bundled;
      }
    }
  }

  JsonValue manifest = JsonValue::object();
  manifest["format"] = "clienix_full_backup_v2";
  manifest["version"] = CLIENIX_APP_VERSION;
  manifest["backend"] = backend_;
  manifest["exported_at"] = db_dump.get("exported_at").as_string();
  manifest["files_bundled"] = files_bundled;
  manifest["files_missing"] = files_missing;
  manifest["doc_files"] = doc_files_map;

  std::vector<xlsx_compat::ZipStreamSource> all_entries;
  all_entries.reserve(file_sources.size() + 2);
  {
    xlsx_compat::ZipStreamSource m_src;
    m_src.entry_name = "manifest.json";
    m_src.is_file = false;
    m_src.memory_bytes = manifest.dump(2);
    all_entries.push_back(std::move(m_src));

    xlsx_compat::ZipStreamSource d_src;
    d_src.entry_name = "database.json";
    d_src.is_file = false;
    d_src.memory_bytes = db_dump.dump(2);
    all_entries.push_back(std::move(d_src));
  }
  for (auto& fs_item : file_sources) {
    all_entries.push_back(std::move(fs_item));
  }

  std::string zip_err;
  if (!xlsx_compat::write_store_zip_to_file(u8p(dest_file), all_entries, zip_err)) {
    return make_error(zip_err.empty() ? "تعذر حفظ حزمة النسخة الاحتياطية (.zip)." : zip_err);
  }

  log_action(actor_username, "نسخ احتياطي كامل (ZIP)",
             dest_file + " (ملفات: " + std::to_string(files_bundled) + ")");
  JsonValue res = make_ok();
  res["file"] = dest_file;
  res["files_bundled"] = files_bundled;
  res["files_missing"] = files_missing;
  return res;
}

JsonValue DbEngine::restore_backup(const std::string& backup_file, const std::string& actor_username) {
  if (!is_admin_user(actor_username)) {
    return make_error("استعادة النسخ الاحتياطية متاحة للمدير العام فقط.");
  }
  std::error_code ec;
  fs::path src_path = u8p(backup_file);
  if (!fs::exists(src_path, ec) || !fs::is_regular_file(src_path, ec)) {
    return make_error("ملف النسخة الاحتياطية غير موجود.");
  }

  std::string ext = to_lower_ascii(p8(src_path.extension()));
  JsonValue db_json;
  JsonValue manifest_json = JsonValue::object();
  std::vector<xlsx_compat::ZipEntryInfo> zip_entries;
  int64_t restored_files = 0;

  if (ext == ".json") {
    std::string raw = read_text_file(src_path);
    bool ok = false;
    db_json = JsonValue::parse(raw, &ok);
    if (!ok || !db_json.is_object()) {
      return make_error("ملف النسخة الاحتياطية JSON غير صالح.");
    }
  } else {
    std::string zerr;
    if (!xlsx_compat::list_zip_file_entries(src_path, zip_entries, zerr)) {
      return make_error(zerr.empty() ? "تعذر قراءة حزمة النسخة الاحتياطية (.zip)." : zerr);
    }
    const xlsx_compat::ZipEntryInfo* db_entry = nullptr;
    const xlsx_compat::ZipEntryInfo* mf_entry = nullptr;
    for (const auto& ze : zip_entries) {
      if (ze.name == "database.json") db_entry = &ze;
      else if (ze.name == "manifest.json") mf_entry = &ze;
    }
    if (!db_entry) {
      return make_error("حزمة النسخة الاحتياطية لا تحتوي على ملف database.json.");
    }
    std::string db_str;
    if (!xlsx_compat::extract_zip_entry_to_memory(src_path, *db_entry, db_str, zerr)) {
      return make_error(zerr.empty() ? "تعذر فك ملف البيانات من الحزمة." : zerr);
    }
    bool ok = false;
    db_json = JsonValue::parse(db_str, &ok);
    if (!ok || !db_json.is_object()) {
      return make_error("محتوى database.json داخل الحزمة تالف أو غير صالح.");
    }
    if (mf_entry) {
      std::string mf_str;
      if (xlsx_compat::extract_zip_entry_to_memory(src_path, *mf_entry, mf_str, zerr)) {
        bool mok = false;
        JsonValue parsed_mf = JsonValue::parse(mf_str, &mok);
        if (mok && parsed_mf.is_object()) manifest_json = parsed_mf;
      }
    }

    fs::create_directories(u8p(archive_dir_), ec);
    for (const auto& ze : zip_entries) {
      std::string lc = to_lower_ascii(ze.name);
      std::string sub_rel;
      if (lc.rfind("archive/", 0) == 0) sub_rel = ze.name.substr(8);
      else if (lc.rfind("files/", 0) == 0) sub_rel = ze.name.substr(6);
      else continue;

      std::string clean_sub;
      if (!xlsx_compat::sanitize_zip_rel_path(sub_rel, clean_sub)) continue;
      fs::path target_file = u8p(archive_dir_) / u8p(clean_sub);
      if (!xlsx_compat::extract_zip_entry_to_file(src_path, ze, target_file, zerr)) {
        return make_error(zerr.empty() ? ("تعذر استعادة الملف: " + clean_sub) : zerr);
      }
      ++restored_files;
    }
  }

  std::lock_guard<std::recursive_mutex> lk(mu_);
  JsonValue tables = db_json.get("tables");

  // Legacy v1 JSON backup support (clients / archived_clients / users / reminders)
  if (!tables.is_object()) {
    int64_t restored_clients = 0;
    auto import_legacy_client_arr = [&](const JsonValue& arr, int archived_flag) {
      for (const auto& c : arr.as_array()) {
        std::string cname = trim_str(c.get("client_name").as_string());
        std::string fnum = sql_compat::normalize_digits(trim_str(c.get("file_number").as_string()));
        std::string fsub = sql_compat::normalize_digits(trim_str(c.get("file_sub").as_string()));
        std::string tax = sql_compat::normalize_digits(trim_str(c.get("tax_number").as_string()));
        std::string comm = sql_compat::normalize_digits(trim_str(c.get("commercial_register").as_string()));
        std::string nat_id = sql_compat::normalize_digits(trim_str(c.get("national_id").as_string()));
        if (cname.empty() || fnum.empty()) continue;
        if (exec_sql(
              "INSERT OR IGNORE INTO clients (client_name, file_number, file_sub, tax_number, commercial_register, national_id, activity, phone, contact_person, address, tax_office, notes, archived) "
              "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
              {DbParam::from_text(cname), DbParam::from_text(fnum), DbParam::from_text(fsub),
               DbParam::from_text(tax), DbParam::from_text(comm), DbParam::from_text(nat_id),
               DbParam::from_text(c.get("activity").as_string()), DbParam::from_text(c.get("phone").as_string()),
               DbParam::from_text(c.get("contact_person").as_string()), DbParam::from_text(c.get("address").as_string()),
               DbParam::from_text(c.get("tax_office").as_string()), DbParam::from_text(c.get("notes").as_string()), DbParam::from_int(archived_flag)})) {
          ++restored_clients;
        }
      }
    };
    import_legacy_client_arr(db_json.get("clients"), 0);
    import_legacy_client_arr(db_json.get("archived_clients"), 1);
    bump_sync();
    log_action(actor_username, "استعادة نسخة احتياطية (JSON قديم)", backup_file);
    JsonValue res = make_ok();
    res["restored_clients"] = restored_clients;
    res["restored_docs"] = static_cast<int64_t>(0);
    res["restored_files"] = restored_files;
    return res;
  }

  // Full v2 ZIP backup restoration
  if (!is_pg()) {
    exec_sql("PRAGMA foreign_keys = OFF");
  }

  const std::vector<std::string> delete_order = {
    "document_text_index", "documents", "folders", "client_files",
    "client_portals", "client_reports", "reminders", "user_client_files", "user_clients",
    "client_custom_values", "custom_client_fields", "audit_log", "clients"
  };
  for (const auto& tbl : delete_order) {
    exec_sql("DELETE FROM " + tbl);
  }

  const JsonValue& doc_files_map = manifest_json.get("doc_files");
  bool restore_users = !tables.get("users").as_array().empty();
  if (restore_users) {
    exec_sql("DELETE FROM user_presence");
    exec_sql("DELETE FROM users");
  }

  const std::vector<std::string> insert_order = {
    "users", "clients", "client_files", "folders", "documents",
    "document_text_index", "client_portals", "client_reports", "reminders", "user_clients", "user_client_files",
    "custom_client_fields", "client_custom_values", "audit_log"
  };

  int64_t restored_clients = 0;
  int64_t restored_docs = 0;

  for (const auto& tbl : insert_order) {
    if (tbl == "users" && !restore_users) continue;
    const auto& rows = tables.get(tbl).as_array();
    for (const auto& row_val : rows) {
      if (!row_val.is_object()) continue;
      std::string col_names, placeholders;
      std::vector<DbParam> params;
      int64_t doc_id_for_row = row_val.get("id").as_int(0);

      for (const auto& [col, val] : row_val.as_object()) {
        if (!is_safe_sql_ident(col)) continue;
        if (!col_names.empty()) {
          col_names += ", ";
          placeholders += ", ";
        }
        col_names += col;
        placeholders += "?";

        if (tbl == "folders" && col == "parent_id" && val.is_number() && val.as_int(0) <= 0) {
          params.push_back(DbParam::null());
        } else if (tbl == "documents" && col == "folder_id" && val.is_number() && val.as_int(0) <= 0) {
          params.push_back(DbParam::null());
        } else if (tbl == "documents" && col == "file_path") {
          std::string mapped_zip = doc_files_map.get(std::to_string(doc_id_for_row)).as_string();
          if (!mapped_zip.empty()) {
            std::string lc = to_lower_ascii(mapped_zip);
            std::string sub_rel = (lc.rfind("archive/", 0) == 0) ? mapped_zip.substr(8) : mapped_zip;
            std::string clean_sub;
            if (xlsx_compat::sanitize_zip_rel_path(sub_rel, clean_sub)) {
              fs::path restored_abs = u8p(archive_dir_) / u8p(clean_sub);
              std::string stored_rel = p8(fs::relative(restored_abs, u8p(data_dir_), ec));
              if (ec || stored_rel.empty() || stored_rel.rfind("..", 0) == 0) {
                ec.clear();
                stored_rel = p8(restored_abs);
              }
              params.push_back(DbParam::from_text(stored_rel));
            } else {
              params.push_back(json_to_db_param(val));
            }
          } else {
            params.push_back(json_to_db_param(val));
          }
        } else {
          params.push_back(json_to_db_param(val));
        }
      }

      if (col_names.empty()) continue;
      std::string sql = "INSERT INTO " + tbl + " (" + col_names + ") VALUES (" + placeholders + ")";
      if (exec_sql(sql, params)) {
        if (tbl == "clients") ++restored_clients;
        else if (tbl == "documents") ++restored_docs;
      }
    }

    if (is_pg() && tbl != "document_text_index" && tbl != "user_clients" && tbl != "user_client_files" && tbl != "client_custom_values") {
      exec_sql("SELECT setval(pg_get_serial_sequence('" + tbl + "', 'id'), COALESCE((SELECT MAX(id) FROM " + tbl + "), 1), true)");
    }
  }

  if (!is_pg()) {
    exec_sql("PRAGMA foreign_keys = ON");
  }

  std::string post_err;
  ensure_schema(post_err);
  bump_sync();
  log_action(actor_username, "استعادة نسخة احتياطية كاملة (ZIP)",
             backup_file + " (عملاء: " + std::to_string(restored_clients) +
             "، مستندات: " + std::to_string(restored_docs) +
             "، ملفات: " + std::to_string(restored_files) + ")");

  JsonValue res = make_ok();
  res["restored_clients"] = restored_clients;
  res["restored_docs"] = restored_docs;
  res["restored_files"] = restored_files;
  return res;
}

JsonValue DbEngine::save_backup_config(bool enabled, int interval_days, const std::string& folder, const std::string& actor_username) {
  std::lock_guard<std::recursive_mutex> lk(mu_);
  std::string clean_dir = trim_str(folder);
  if (enabled && clean_dir.empty()) {
    return make_error("حدد مجلد حفظ النسخ الاحتياطي التلقائي أولًا.");
  }
  auto_backup_cfg_.enabled = enabled;
  auto_backup_cfg_.interval_days = (interval_days >= 1) ? interval_days : 7;
  auto_backup_cfg_.folder = clean_dir;
  if (!save_office_config()) {
    return make_error("تعذر حفظ إعدادات النسخ الاحتياطي.");
  }
  log_action(actor_username, "تحديث إعدادات النسخ الاحتياطي التلقائي",
             (enabled ? "مفعّل كل " + std::to_string(auto_backup_cfg_.interval_days) + " يوم" : "متوقف"));
  JsonValue res = make_ok();
  res["runtime"] = get_runtime_info();
  return res;
}

JsonValue DbEngine::run_auto_backup_if_due(bool force, const std::string& actor_username) {
  std::lock_guard<std::recursive_mutex> lk(mu_);
  if (!force && !auto_backup_cfg_.enabled) {
    JsonValue res = make_ok();
    res["ran"] = false;
    return res;
  }
  if (auto_backup_cfg_.folder.empty()) {
    if (force) return make_error("حدد مجلد حفظ النسخ الاحتياطي أولًا.");
    JsonValue res = make_ok();
    res["ran"] = false;
    return res;
  }
  int64_t now_ts = epoch_seconds();
  int64_t interval_sec = static_cast<int64_t>(std::max(1, auto_backup_cfg_.interval_days)) * 86400LL;
  if (!force && auto_backup_cfg_.last_backup_ts > 0 && (now_ts - auto_backup_cfg_.last_backup_ts) < interval_sec) {
    JsonValue res = make_ok();
    res["ran"] = false;
    return res;
  }

  std::string ts_tag = now_iso();
  for (char& ch : ts_tag) {
    if (ch == ':' || ch == ' ') ch = (ch == ' ') ? '_' : '-';
  }
  fs::path dir = u8p(auto_backup_cfg_.folder);
  std::error_code ec;
  fs::create_directories(dir, ec);
  if (ec) {
    return make_error("تعذر إنشاء أو فتح مجلد النسخ الاحتياطي: " + auto_backup_cfg_.folder);
  }

  fs::path zip_dest = dir / u8p("clienix_auto_backup_" + ts_tag + ".zip");
  JsonValue br = create_backup(p8(zip_dest), actor_username.empty() ? "system" : actor_username);
  if (!br.get("ok").as_bool(false)) return br;

  auto_backup_cfg_.last_backup_ts = now_ts;
  auto_backup_cfg_.last_backup_at = now_iso();
  auto_backup_cfg_.last_backup_file = p8(zip_dest);
  save_office_config();

  JsonValue res = make_ok();
  res["ran"] = true;
  res["file"] = auto_backup_cfg_.last_backup_file;
  res["files_bundled"] = br.get("files_bundled").as_int(0);
  res["runtime"] = get_runtime_info();
  return res;
}

namespace {
inline std::unordered_map<int64_t, std::unordered_map<std::string, xlsx_compat::PortalSheetData>> load_portals_by_client_map(
    const std::vector<DbRow>& portal_rows) {
  std::unordered_map<int64_t, std::unordered_map<std::string, xlsx_compat::PortalSheetData>> by_client;
  for (const auto& pr : portal_rows) {
    int64_t cid = pr.at("client_id").as_int(0);
    std::string pk = pr.at("portal_key").as_string();
    if (cid <= 0 || pk.empty()) continue;
    xlsx_compat::PortalSheetData d;
    d.portal_user = pr.at("portal_user").as_string();
    d.portal_password = pr.at("portal_password").as_string();
    d.gmail_email = pr.at("gmail_email").as_string();
    d.gmail_password = pr.at("gmail_password").as_string();
    by_client[cid][pk] = std::move(d);
  }
  return by_client;
}
} // namespace

JsonValue DbEngine::export_clients_csv(const std::string& dest_csv_path, const std::string& actor_username) {
  UserViewPerms vp;
  bool restricted = false;
  int64_t uid = 0;
  if (!trim_str(actor_username).empty()) {
    auto urows = query_rows(
      "SELECT id, role, client_scope, COALESCE(can_view_phone, 1) AS can_view_phone, COALESCE(can_view_national_id, 1) AS can_view_national_id, "
      "COALESCE(can_view_tax_number, 1) AS can_view_tax_number, COALESCE(can_view_commercial_register, 1) AS can_view_commercial_register, "
      "COALESCE(can_view_address, 1) AS can_view_address, COALESCE(can_view_tax_office, 1) AS can_view_tax_office, "
      "COALESCE(can_view_portals, 1) AS can_view_portals FROM users WHERE username = ?",
      {DbParam::from_text(trim_str(actor_username))});
    if (!urows.empty()) {
      vp = resolve_view_perms(&urows[0]);
      restricted = (urows[0]["role"].as_string() != "admin" && urows[0]["client_scope"].as_string() == "selected");
      uid = urows[0]["id"].as_int(0);
    }
  }
  std::string csql = "SELECT id, client_name, file_number, file_sub, tax_number, commercial_register, COALESCE(national_id, '') AS national_id, address, COALESCE(tax_office, '') AS tax_office, COALESCE(legal_entity, '') AS legal_entity, activity, phone, contact_person, notes FROM clients ";
  std::vector<DbParam> cparams;
  if (restricted) {
    csql += "WHERE id IN (SELECT client_id FROM user_clients WHERE user_id = ?) ";
    cparams.push_back(DbParam::from_int(uid));
  }
  csql += "ORDER BY display_order ASC, id ASC";
  auto rows = query_rows(csql, cparams);
  auto portal_rows = vp.portals ? query_rows("SELECT client_id, portal_key, portal_user, portal_password, gmail_email, gmail_password FROM client_portals") : DbRows{};
  auto by_client = load_portals_by_client_map(portal_rows);

  std::string out = "\xEF\xBB\xBF"; // UTF-8 BOM for Excel Arabic support
  out += "اسم العميل,رقم الملف,فرعي,رقم التسجيل,رقم السجل,الرقم القومي,العنوان,المأمورية التابع لها,الكيان القانوني,النشاط,رقم التليفون,المسؤول,ملاحظات,"
         "اسم مستخدم الضرائب العامة,كلمة سر الضرائب العامة,بريد الضرائب العامة,كلمة سر بريد الضرائب العامة,"
         "اسم مستخدم الساب,كلمة سر الساب,بريد الساب,كلمة سر بريد الساب,"
         "اسم مستخدم الفاتورة الإلكترونية,كلمة سر الفاتورة الإلكترونية,بريد الفاتورة الإلكترونية,كلمة سر بريد الفاتورة الإلكترونية\r\n";

  for (auto& r : rows) {
    mask_client_row(r, vp);
    int64_t cid = r.at("id").as_int(0);
    const auto& pm = by_client[cid];
    auto get_p = [&](const char* key) -> xlsx_compat::PortalSheetData {
      if (!vp.portals) return {};
      auto it = pm.find(key);
      return (it != pm.end()) ? it->second : xlsx_compat::PortalSheetData{};
    };
    const auto tp = get_p("tax");
    const auto sp = get_p("sab");
    const auto ep = get_p("einvoice");

    out += csv_escape(r.at("client_name").as_string()) + "," +
           csv_escape(r.at("file_number").as_string()) + "," +
           csv_escape(r.at("file_sub").as_string()) + "," +
           csv_escape(r.at("tax_number").as_string()) + "," +
           csv_escape(r.at("commercial_register").as_string()) + "," +
           csv_escape(r.at("national_id").as_string()) + "," +
           csv_escape(r.at("address").as_string()) + "," +
           csv_escape(r.at("tax_office").as_string()) + "," +
           csv_escape(sql_compat::legal_entity_code(r.at("legal_entity").as_string())) + "," +
           csv_escape(r.at("activity").as_string()) + "," +
           csv_escape(r.at("phone").as_string()) + "," +
           csv_escape(r.at("contact_person").as_string()) + "," +
           csv_escape(r.at("notes").as_string()) + "," +
           csv_escape(tp.portal_user) + "," + csv_escape(tp.portal_password) + "," +
           csv_escape(tp.gmail_email) + "," + csv_escape(tp.gmail_password) + "," +
           csv_escape(sp.portal_user) + "," + csv_escape(sp.portal_password) + "," +
           csv_escape(sp.gmail_email) + "," + csv_escape(sp.gmail_password) + "," +
           csv_escape(ep.portal_user) + "," + csv_escape(ep.portal_password) + "," +
           csv_escape(ep.gmail_email) + "," + csv_escape(ep.gmail_password) + "\r\n";
  }
  if (!write_text_file_atomic(dest_csv_path, out)) {
    return make_error("تعذر حفظ ملف التصدير.");
  }
  return make_ok();
}

JsonValue DbEngine::export_clients_template_xlsx(const std::string& dest_xlsx_path) {
  auto bytes = xlsx_compat::generate_clients_template_xlsx_bytes();
  if (!write_binary_file_atomic(u8p(dest_xlsx_path), bytes)) {
    return make_error("تعذر حفظ نموذج شيت الإكسل.");
  }
  return make_ok();
}

JsonValue DbEngine::export_clients_xlsx(const std::string& dest_xlsx_path, const std::string& actor_username) {
  UserViewPerms vp;
  bool restricted = false;
  int64_t uid = 0;
  if (!trim_str(actor_username).empty()) {
    auto urows = query_rows(
      "SELECT id, role, client_scope, COALESCE(can_view_phone, 1) AS can_view_phone, COALESCE(can_view_national_id, 1) AS can_view_national_id, "
      "COALESCE(can_view_tax_number, 1) AS can_view_tax_number, COALESCE(can_view_commercial_register, 1) AS can_view_commercial_register, "
      "COALESCE(can_view_address, 1) AS can_view_address, COALESCE(can_view_tax_office, 1) AS can_view_tax_office, "
      "COALESCE(can_view_portals, 1) AS can_view_portals FROM users WHERE username = ?",
      {DbParam::from_text(trim_str(actor_username))});
    if (!urows.empty()) {
      vp = resolve_view_perms(&urows[0]);
      restricted = (urows[0]["role"].as_string() != "admin" && urows[0]["client_scope"].as_string() == "selected");
      uid = urows[0]["id"].as_int(0);
    }
  }
  std::string csql = "SELECT id, client_name, file_number, file_sub, tax_number, commercial_register, COALESCE(national_id, '') AS national_id, address, COALESCE(tax_office, '') AS tax_office, COALESCE(legal_entity, '') AS legal_entity, activity, phone, contact_person, notes FROM clients ";
  std::vector<DbParam> cparams;
  if (restricted) {
    csql += "WHERE id IN (SELECT client_id FROM user_clients WHERE user_id = ?) ";
    cparams.push_back(DbParam::from_int(uid));
  }
  csql += "ORDER BY display_order ASC, id ASC";
  auto rows = query_rows(csql, cparams);
  auto portal_rows = vp.portals ? query_rows("SELECT client_id, portal_key, portal_user, portal_password, gmail_email, gmail_password FROM client_portals") : DbRows{};
  auto by_client = load_portals_by_client_map(portal_rows);

  std::vector<xlsx_compat::ImportedClientRow> items;
  items.reserve(rows.size());
  for (auto& r : rows) {
    mask_client_row(r, vp);
    xlsx_compat::ImportedClientRow item;
    int64_t cid = r.at("id").as_int(0);
    item.client_name = r.at("client_name").as_string();
    item.file_number = r.at("file_number").as_string();
    item.file_sub = r.at("file_sub").as_string();
    item.tax_number = r.at("tax_number").as_string();
    item.commercial_register = r.at("commercial_register").as_string();
    item.national_id = r.at("national_id").as_string();
    item.address = r.at("address").as_string();
    item.tax_office = r.at("tax_office").as_string();
    item.legal_entity = sql_compat::legal_entity_code(r.at("legal_entity").as_string());
    item.activity = r.at("activity").as_string();
    item.phone = r.at("phone").as_string();
    item.contact_person = r.at("contact_person").as_string();
    item.notes = r.at("notes").as_string();
    if (vp.portals) {
      if (auto cit = by_client.find(cid); cit != by_client.end()) {
        if (auto pit = cit->second.find("tax"); pit != cit->second.end()) item.tax_portal = pit->second;
        if (auto pit = cit->second.find("sab"); pit != cit->second.end()) item.sab_portal = pit->second;
        if (auto pit = cit->second.find("einvoice"); pit != cit->second.end()) item.einvoice_portal = pit->second;
      }
    }
    items.push_back(std::move(item));
  }
  auto bytes = xlsx_compat::generate_clients_xlsx_bytes(items);
  if (!write_binary_file_atomic(u8p(dest_xlsx_path), bytes)) {
    return make_error("تعذر حفظ ملف الإكسل.");
  }
  return make_ok();
}

JsonValue DbEngine::import_clients_sheet(const std::string& file_path, const std::string& actor_username, bool default_archived) {
  std::string ext = to_lower_ascii(p8(u8p(file_path).extension()));
  std::vector<std::vector<std::string>> raw_rows;

  if (ext == ".xlsx") {
    auto bytes = read_binary_file(u8p(file_path));
    if (bytes.empty()) return make_error("تعذر قراءة ملف الإكسل أو الملف فارغ.");
    std::string err;
    if (!xlsx_compat::parse_xlsx_bytes(bytes, raw_rows, err)) {
      return make_error(err.empty() ? "تعذر قراءة ملف الإكسل (.xlsx)." : err);
    }
  } else if (ext == ".csv" || ext == ".txt" || ext == ".tsv") {
    std::string raw = read_text_file(file_path);
    if (raw.empty()) return make_error("تعذر قراءة الملف أو الملف فارغ.");
    raw_rows = xlsx_compat::parse_csv_rows(ensure_utf8_text(raw));
  } else {
    return make_error("صيغة الملف غير مدعومة. استخدم ملف Excel (.xlsx) أو (.csv).");
  }

  if (raw_rows.empty()) return make_error("الملف لا يحتوي على صفوف بيانات.");

  auto col_map = xlsx_compat::detect_client_sheet_columns(raw_rows[0]);
  size_t start_idx = col_map.has_header ? 1 : 0;

  int added = 0;
  int merged = 0;
  int skipped = 0;
  JsonValue errs = JsonValue::array();

  {
    std::lock_guard<std::recursive_mutex> lk(mu_);
    struct BatchReset {
      DbEngine* eng;
      bool in_tx;
      ~BatchReset() {
        eng->bulk_batch_ = false;
        if (in_tx) eng->commit_tx();
      }
    };
    bulk_batch_ = true;
    BatchReset guard{this, (!is_pg() && begin_tx())};

    for (size_t i = start_idx; i < raw_rows.size(); ++i) {
      auto mapped = xlsx_compat::map_client_row(raw_rows[i], col_map);
      if (mapped.client_name.empty() && mapped.file_number.empty()) continue;

      JsonValue payload = JsonValue::object();
      payload["client_name"] = mapped.client_name;
      payload["file_number"] = mapped.file_number;
      payload["file_sub"] = mapped.file_sub;
      payload["tax_number"] = mapped.tax_number;
      payload["commercial_register"] = mapped.commercial_register;
      payload["national_id"] = mapped.national_id;
      payload["address"] = mapped.address;
      payload["tax_office"] = mapped.tax_office;
      payload["legal_entity"] = sql_compat::normalize_legal_entity(mapped.legal_entity);
      payload["activity"] = mapped.activity;
      payload["phone"] = mapped.phone;
      payload["contact_person"] = mapped.contact_person;
      payload["notes"] = mapped.notes;
      payload["archived"] = default_archived;

      JsonValue r = add_client(payload, actor_username);
      if (r.get("ok").as_bool(false)) {
        int64_t new_cid = r.get("client_id").as_int(0);
        if (new_cid > 0) {
          auto save_portal_if_present = [&](const char* key, const xlsx_compat::PortalSheetData& pd) {
            if (!pd.has_any()) return;
            JsonValue pp = JsonValue::object();
            pp["portal_key"] = key;
            pp["portal_user"] = pd.portal_user;
            pp["portal_password"] = pd.portal_password;
            pp["gmail_email"] = pd.gmail_email;
            pp["gmail_password"] = pd.gmail_password;
            pp["notes"] = "";
            save_client_portal(new_cid, pp, actor_username);
          };
          save_portal_if_present("tax", mapped.tax_portal);
          save_portal_if_present("sab", mapped.sab_portal);
          save_portal_if_present("einvoice", mapped.einvoice_portal);
        }
        if (r.get("merged_as_subfile").as_bool(false)) ++merged;
        else ++added;
      } else {
        ++skipped;
        if (errs.as_array().size() < 5) {
          errs.as_array_mut().push_back(JsonValue("صف " + std::to_string(i + 1) + ": " + r.get("error").as_string()));
        }
      }
    }
  }

  if (added > 0 || merged > 0) {
    log_action(actor_username, "استيراد شيت عملاء",
               std::string(default_archived ? "[حفظ] " : "[نشطون] ") +
               "إضافة " + std::to_string(added) + " عميل + دمج " + std::to_string(merged) + " ملف فرعي");
    bump_sync();
  }

  JsonValue res = make_ok();
  res["added"] = static_cast<int64_t>(added);
  res["merged"] = static_cast<int64_t>(merged);
  res["skipped"] = static_cast<int64_t>(skipped);
  res["archived"] = default_archived;
  res["errors"] = errs;
  return res;
}

JsonValue DbEngine::import_clients_csv(const std::string& csv_path, const std::string& actor_username, bool default_archived) {
  return import_clients_sheet(csv_path, actor_username, default_archived);
}

} // namespace clienix::db
