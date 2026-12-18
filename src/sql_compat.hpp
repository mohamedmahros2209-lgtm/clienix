#pragma once

#include <array>
#include <cctype>
#include <regex>
#include <string>
#include <vector>

namespace clienix::sql_compat {

inline std::string normalize_digits(const std::string& input) {
  std::string out;
  out.reserve(input.size());
  for (size_t i = 0; i < input.size();) {
    unsigned char b0 = static_cast<unsigned char>(input[i]);
    if (b0 < 0x80) {
      out.push_back(static_cast<char>(b0));
      ++i;
      continue;
    }
    // Arabic-Indic digits U+0660..U+0669 -> UTF-8: D9 A0..D9 A9
    // Extended Arabic-Indic U+06F0..U+06F9 -> UTF-8: DB B0..DB B9
    if (i + 1 < input.size()) {
      unsigned char b1 = static_cast<unsigned char>(input[i + 1]);
      if (b0 == 0xD9 && b1 >= 0xA0 && b1 <= 0xA9) {
        out.push_back(static_cast<char>('0' + (b1 - 0xA0)));
        i += 2;
        continue;
      }
      if (b0 == 0xDB && b1 >= 0xB0 && b1 <= 0xB9) {
        out.push_back(static_cast<char>('0' + (b1 - 0xB0)));
        i += 2;
        continue;
      }
    }
    out.push_back(input[i]);
    ++i;
  }
  return out;
}

inline bool validate_tax_number(const std::string& raw, std::string& normalized_out, std::string& err_out) {
  std::string norm = normalize_digits(raw);
  std::string cleaned;
  cleaned.reserve(norm.size());
  for (char c : norm) {
    if (std::isspace(static_cast<unsigned char>(c)) || c == '-') continue;
    cleaned.push_back(c);
  }

  if (cleaned.size() != 9) {
    err_out = "رقم التسجيل الضريبي لازم يكون 9 أرقام بالظبط (أرقام فقط).";
    return false;
  }
  for (char c : cleaned) {
    if (c < '0' || c > '9') {
      err_out = "رقم التسجيل الضريبي لازم يكون 9 أرقام بالظبط (أرقام فقط).";
      return false;
    }
  }
  normalized_out = cleaned;
  err_out.clear();
  return true;
}

inline const std::array<const char*, 9>& legal_entity_labels() {
  static const std::array<const char*, 9> kLabels = {
    "فردي",
    "توصية بسيطة",
    "تضامن",
    "شركة واقع",
    "واقع ورثة",
    "ذات مسؤولية محدودة",
    "شخص واحد",
    "توصية بالأسهم",
    "مساهمة"
  };
  return kLabels;
}

inline std::string normalize_legal_entity(const std::string& raw) {
  std::string s = normalize_digits(raw);
  size_t a = 0;
  while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
  size_t b = s.size();
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
  s = s.substr(a, b - a);
  if (s.empty()) return "";

  const auto& labels = legal_entity_labels();
  // Pure number 1..9 or "1 - فردي" / "1. فردي"
  if (s[0] >= '1' && s[0] <= '9') {
    bool is_pure_code = (s.size() == 1);
    if (!is_pure_code && (s[1] == '.' || s[1] == '-' || s[1] == ')' || std::isspace(static_cast<unsigned char>(s[1])))) {
      is_pure_code = true;
    }
    if (is_pure_code) {
      int idx = s[0] - '1';
      return labels[static_cast<size_t>(idx)];
    }
  }
  for (const char* lbl : labels) {
    if (s == lbl) return lbl;
  }
  return s;
}

inline std::string legal_entity_code(const std::string& raw) {
  std::string norm = normalize_legal_entity(raw);
  if (norm.empty()) return "";
  const auto& labels = legal_entity_labels();
  for (size_t i = 0; i < labels.size(); ++i) {
    if (norm == labels[i]) return std::to_string(i + 1);
  }
  return raw;
}

inline std::string safe_fs_name(const std::string& text) {
  std::string out;
  out.reserve(text.size());
  for (char c : text) {
    if (c == '\\' || c == '/' || c == ':' || c == '*' || c == '?' ||
        c == '"' || c == '<' || c == '>' || c == '|') {
      out.push_back('_');
    } else {
      out.push_back(c);
    }
  }
  while (!out.empty() && std::isspace(static_cast<unsigned char>(out.front()))) out.erase(out.begin());
  while (!out.empty() && (std::isspace(static_cast<unsigned char>(out.back())) || out.back() == '.')) out.pop_back();
  return out.empty() ? "_" : out;
}

inline std::string translate_sql_to_postgres(const std::string& sql_in) {
  std::string s = sql_in;
  // Convert INSERT OR IGNORE INTO -> INSERT INTO ... ON CONFLICT DO NOTHING
  bool had_or_ignore = false;
  {
    static const std::regex re_ignore(R"(\bINSERT\s+OR\s+IGNORE\s+INTO\b)", std::regex::icase);
    if (std::regex_search(s, re_ignore)) {
      had_or_ignore = true;
      s = std::regex_replace(s, re_ignore, "INSERT INTO");
    }
  }
  // Convert INTEGER PRIMARY KEY AUTOINCREMENT -> SERIAL PRIMARY KEY
  {
    static const std::regex re_auto(R"(\bINTEGER\s+PRIMARY\s+KEY\s+AUTOINCREMENT\b)", std::regex::icase);
    s = std::regex_replace(s, re_auto, "SERIAL PRIMARY KEY");
  }
  // Convert DATETIME('now') -> CURRENT_TIMESTAMP
  {
    static const std::regex re_dt(R"(\bDATETIME\s*\(\s*'now'\s*\))", std::regex::icase);
    s = std::regex_replace(s, re_dt, "CURRENT_TIMESTAMP");
  }

  // Convert positional '?' placeholders outside single/double quotes into $1, $2, ...
  std::string out;
  out.reserve(s.size() + 32);
  bool in_single = false;
  bool in_double = false;
  int param_idx = 1;
  for (size_t i = 0; i < s.size(); ++i) {
    char ch = s[i];
    if (ch == '\'' && !in_double) {
      out.push_back(ch);
      if (in_single && i + 1 < s.size() && s[i + 1] == '\'') {
        out.push_back('\'');
        ++i;
      } else {
        in_single = !in_single;
      }
      continue;
    }
    if (ch == '"' && !in_single) {
      in_double = !in_double;
      out.push_back(ch);
      continue;
    }
    if (ch == '?' && !in_single && !in_double) {
      out.push_back('$');
      out += std::to_string(param_idx++);
      continue;
    }
    out.push_back(ch);
  }

  if (had_or_ignore) {
    // Strip trailing whitespace/semicolon cleanly before appending ON CONFLICT DO NOTHING
    while (!out.empty() && std::isspace(static_cast<unsigned char>(out.back()))) out.pop_back();
    if (!out.empty() && out.back() == ';') out.pop_back();
    out += " ON CONFLICT DO NOTHING";
  }
  return out;
}

inline std::vector<std::string> sqlite_schema_statements() {
  return {
    "CREATE TABLE IF NOT EXISTS users ("
    "id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "username TEXT UNIQUE NOT NULL,"
    "password_hash TEXT NOT NULL,"
    "role TEXT DEFAULT 'admin',"
    "can_add INTEGER NOT NULL DEFAULT 1,"
    "can_edit INTEGER NOT NULL DEFAULT 1,"
    "can_delete INTEGER NOT NULL DEFAULT 1,"
    "can_upload INTEGER NOT NULL DEFAULT 1,"
    "client_scope TEXT NOT NULL DEFAULT 'all',"
    "is_active INTEGER NOT NULL DEFAULT 1,"
    "can_view_phone INTEGER NOT NULL DEFAULT 1,"
    "can_view_national_id INTEGER NOT NULL DEFAULT 1,"
    "can_view_tax_number INTEGER NOT NULL DEFAULT 1,"
    "can_view_commercial_register INTEGER NOT NULL DEFAULT 1,"
    "can_view_address INTEGER NOT NULL DEFAULT 1,"
    "can_view_tax_office INTEGER NOT NULL DEFAULT 1,"
    "can_view_portals INTEGER NOT NULL DEFAULT 1,"
    "can_view_reports INTEGER NOT NULL DEFAULT 1,"
    "email TEXT NOT NULL DEFAULT '',"
    "avatar_b64 TEXT NOT NULL DEFAULT '')",

    "CREATE TABLE IF NOT EXISTS clients ("
    "id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "client_name TEXT NOT NULL,"
    "file_number TEXT NOT NULL,"
    "file_sub TEXT NOT NULL DEFAULT '',"
    "tax_number TEXT NOT NULL,"
    "commercial_register TEXT NOT NULL DEFAULT '',"
    "national_id TEXT NOT NULL DEFAULT '',"
    "activity TEXT NOT NULL DEFAULT '',"
    "phone TEXT NOT NULL DEFAULT '',"
    "whatsapp_number TEXT NOT NULL DEFAULT '',"
    "contact_email TEXT NOT NULL DEFAULT '',"
    "contact_person TEXT NOT NULL DEFAULT '',"
    "address TEXT NOT NULL DEFAULT '',"
    "tax_office TEXT NOT NULL DEFAULT '',"
    "legal_entity TEXT NOT NULL DEFAULT '',"
    "notes TEXT NOT NULL DEFAULT '',"
    "archived INTEGER NOT NULL DEFAULT 0,"
    "is_vat INTEGER NOT NULL DEFAULT 0,"
    "is_withholding INTEGER NOT NULL DEFAULT 0,"
    "display_order INTEGER NOT NULL DEFAULT 0,"
    "created_at TEXT DEFAULT CURRENT_TIMESTAMP)",

    "CREATE TABLE IF NOT EXISTS client_files ("
    "id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "client_id INTEGER NOT NULL REFERENCES clients(id) ON DELETE CASCADE,"
    "file_number TEXT NOT NULL,"
    "file_sub TEXT NOT NULL DEFAULT '',"
    "label TEXT NOT NULL DEFAULT '',"
    "is_hidden INTEGER NOT NULL DEFAULT 0,"
    "is_primary INTEGER NOT NULL DEFAULT 0,"
    "sort_order INTEGER NOT NULL DEFAULT 0,"
    "created_at TEXT DEFAULT CURRENT_TIMESTAMP)",

    "CREATE TABLE IF NOT EXISTS folders ("
    "id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "client_id INTEGER NOT NULL REFERENCES clients(id) ON DELETE CASCADE,"
    "parent_id INTEGER REFERENCES folders(id) ON DELETE CASCADE,"
    "file_id INTEGER,"
    "folder_name TEXT NOT NULL,"
    "created_at TEXT DEFAULT CURRENT_TIMESTAMP)",

    "CREATE UNIQUE INDEX IF NOT EXISTS idx_folders_unique ON folders(client_id, COALESCE(file_id, 0), COALESCE(parent_id, 0), folder_name)",

    "CREATE TABLE IF NOT EXISTS documents ("
    "id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "client_id INTEGER NOT NULL REFERENCES clients(id) ON DELETE CASCADE,"
    "doc_title TEXT NOT NULL,"
    "doc_year TEXT NOT NULL,"
    "doc_date TEXT NOT NULL DEFAULT '',"
    "file_path TEXT NOT NULL,"
    "uploaded_at TEXT DEFAULT CURRENT_TIMESTAMP,"
    "folder_id INTEGER REFERENCES folders(id) ON DELETE SET NULL,"
    "is_deleted INTEGER NOT NULL DEFAULT 0,"
    "deleted_at TEXT NOT NULL DEFAULT '',"
    "deleted_ts INTEGER NOT NULL DEFAULT 0,"
    "deleted_by TEXT NOT NULL DEFAULT '')",

    "CREATE TABLE IF NOT EXISTS document_text_index ("
    "doc_id INTEGER PRIMARY KEY REFERENCES documents(id) ON DELETE CASCADE,"
    "file_mtime REAL NOT NULL DEFAULT 0,"
    "file_size INTEGER NOT NULL DEFAULT 0,"
    "file_ext TEXT NOT NULL DEFAULT '',"
    "normalized_text TEXT NOT NULL DEFAULT '',"
    "raw_text TEXT NOT NULL DEFAULT '',"
    "indexed_at TEXT DEFAULT CURRENT_TIMESTAMP)",

    "CREATE TABLE IF NOT EXISTS client_portals ("
    "id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "client_id INTEGER NOT NULL REFERENCES clients(id) ON DELETE CASCADE,"
    "portal_key TEXT NOT NULL,"
    "portal_user TEXT NOT NULL DEFAULT '',"
    "portal_password TEXT NOT NULL DEFAULT '',"
    "gmail_email TEXT NOT NULL DEFAULT '',"
    "gmail_password TEXT NOT NULL DEFAULT '',"
    "notes TEXT NOT NULL DEFAULT '',"
    "updated_at TEXT DEFAULT CURRENT_TIMESTAMP,"
    "UNIQUE(client_id, portal_key))",

    "CREATE TABLE IF NOT EXISTS reminders ("
    "id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "client_id INTEGER NOT NULL REFERENCES clients(id) ON DELETE CASCADE,"
    "title TEXT NOT NULL,"
    "due_date TEXT NOT NULL,"
    "done INTEGER NOT NULL DEFAULT 0,"
    "created_at TEXT DEFAULT CURRENT_TIMESTAMP)",

    "CREATE TABLE IF NOT EXISTS user_clients ("
    "user_id INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,"
    "client_id INTEGER NOT NULL REFERENCES clients(id) ON DELETE CASCADE,"
    "PRIMARY KEY (user_id, client_id))",

    "CREATE TABLE IF NOT EXISTS user_client_files ("
    "user_id INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,"
    "file_id INTEGER NOT NULL REFERENCES client_files(id) ON DELETE CASCADE,"
    "PRIMARY KEY (user_id, file_id))",

    "CREATE TABLE IF NOT EXISTS custom_client_fields ("
    "id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "field_key TEXT UNIQUE NOT NULL,"
    "label TEXT NOT NULL,"
    "sort_order INTEGER NOT NULL DEFAULT 0,"
    "created_at TEXT DEFAULT CURRENT_TIMESTAMP)",

    "CREATE TABLE IF NOT EXISTS client_custom_values ("
    "client_id INTEGER NOT NULL REFERENCES clients(id) ON DELETE CASCADE,"
    "field_key TEXT NOT NULL,"
    "field_value TEXT NOT NULL DEFAULT '',"
    "PRIMARY KEY (client_id, field_key))",

    "CREATE TABLE IF NOT EXISTS audit_log ("
    "id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "ts TEXT NOT NULL,"
    "username TEXT NOT NULL,"
    "action TEXT NOT NULL,"
    "details TEXT NOT NULL DEFAULT '')",

    "CREATE TABLE IF NOT EXISTS sync_meta ("
    "id INTEGER PRIMARY KEY CHECK (id = 1),"
    "version INTEGER NOT NULL DEFAULT 1,"
    "updated_at TEXT DEFAULT CURRENT_TIMESTAMP)",

    "INSERT OR IGNORE INTO sync_meta (id, version) VALUES (1, 1)",

    "CREATE TABLE IF NOT EXISTS user_presence ("
    "username TEXT PRIMARY KEY,"
    "is_online INTEGER NOT NULL DEFAULT 0,"
    "last_seen_ts REAL NOT NULL DEFAULT 0,"
    "device_name TEXT NOT NULL DEFAULT '',"
    "updated_at TEXT DEFAULT CURRENT_TIMESTAMP)",

    "CREATE TABLE IF NOT EXISTS client_reports ("
    "id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "client_id INTEGER NOT NULL REFERENCES clients(id) ON DELETE CASCADE,"
    "category TEXT NOT NULL,"
    "report_title TEXT NOT NULL DEFAULT '',"
    "report_body TEXT NOT NULL,"
    "created_by TEXT NOT NULL,"
    "created_at TEXT NOT NULL,"
    "updated_by TEXT NOT NULL DEFAULT '',"
    "updated_at TEXT NOT NULL DEFAULT '')",

    "CREATE INDEX IF NOT EXISTS idx_documents_client_folder ON documents(client_id, folder_id)",
    "CREATE INDEX IF NOT EXISTS idx_documents_year ON documents(doc_year)",
    "CREATE INDEX IF NOT EXISTS idx_folders_client_parent ON folders(client_id, parent_id)",
    "CREATE INDEX IF NOT EXISTS idx_client_files_cid ON client_files(client_id)",
    "CREATE INDEX IF NOT EXISTS idx_reminders_due ON reminders(client_id, done, due_date)",
    "CREATE INDEX IF NOT EXISTS idx_audit_username ON audit_log(username)",
    "CREATE INDEX IF NOT EXISTS idx_client_reports_cid ON client_reports(client_id, category)"
  };
}

inline std::vector<std::string> post_migration_index_statements() {
  return {
    "CREATE INDEX IF NOT EXISTS idx_documents_deleted ON documents(is_deleted, deleted_ts)",
    "CREATE INDEX IF NOT EXISTS idx_documents_client_active ON documents(client_id, is_deleted)",
    "CREATE INDEX IF NOT EXISTS idx_clients_tax_number ON clients(tax_number)",
    "CREATE INDEX IF NOT EXISTS idx_clients_file_number ON clients(file_number, file_sub)",
    "CREATE INDEX IF NOT EXISTS idx_ucf_user ON user_client_files(user_id)",
    "CREATE INDEX IF NOT EXISTS idx_ucf_file ON user_client_files(file_id)"
  };
}

} // namespace clienix::sql_compat
