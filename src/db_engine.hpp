#pragma once

#include "json.hpp"

#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#ifndef CLIENIX_APP_VERSION
#define CLIENIX_APP_VERSION "1.0.3"
#endif

namespace clienix::db {

struct DbParam {
  enum class Kind { Null, Int, Double, Text };
  Kind kind = Kind::Null;
  int64_t int_val = 0;
  double double_val = 0.0;
  std::string text_val;

  static DbParam null() { return DbParam{Kind::Null, 0, 0.0, ""}; }
  static DbParam from_int(int64_t v) { return DbParam{Kind::Int, v, 0.0, ""}; }
  static DbParam from_double(double v) { return DbParam{Kind::Double, 0, v, ""}; }
  static DbParam from_text(std::string v) { return DbParam{Kind::Text, 0, 0.0, std::move(v)}; }
};

using DbRow = JsonObject;
using DbRows = std::vector<DbRow>;

struct PgConfig {
  std::string host = "127.0.0.1";
  int port = 5432;
  std::string dbname = "clienix";
  std::string user = "clienix_app";
  std::string password = "";
  std::string sslmode = "prefer";
};

struct AutoBackupConfig {
  bool enabled = false;
  int interval_days = 7;
  std::string folder = "";
  int64_t last_backup_ts = 0;
  std::string last_backup_at = "";
  std::string last_backup_file = "";
};

class DbEngine {
public:
  DbEngine();
  ~DbEngine();

  bool init_runtime(const std::string& app_dir, std::string& err_out);
  void shutdown();

  // Office & DB Configuration
  JsonValue get_runtime_info() const;
  JsonValue get_ui_prefs() const;
  bool save_ui_prefs(const JsonValue& prefs);
  JsonValue load_login_prefs() const;
  bool save_login_prefs(bool remember, const std::string& username, const std::string& password);

  bool test_postgres(const PgConfig& cfg, std::string& msg_out);
  bool set_db_config(const std::string& backend,
                     const PgConfig& cfg,
                     const std::string& data_dir,
                     std::string& err_out);
  bool migrate_sqlite_to_postgres(const std::string& sqlite_path,
                                  const PgConfig& cfg,
                                  std::string& summary_out);

  // Sync & Auth
  int64_t get_sync_version();
  bool is_admin_user(const std::string& actor_username);
  bool has_user_permission(const std::string& actor_username, const std::string& perm_col);
  JsonValue verify_user(const std::string& username, const std::string& password);
  JsonValue check_user_status(const std::string& username);
  void update_user_presence(const std::string& username, bool online);

  // Clients
  JsonValue list_clients(bool archived_only, const std::string& actor_username);
  JsonValue get_client_details(int64_t client_id, const std::string& actor_username = "");
  JsonValue add_client(const JsonValue& payload, const std::string& actor_username);
  JsonValue update_client(int64_t client_id, const JsonValue& payload, const std::string& actor_username);
  JsonValue set_client_archived(int64_t client_id, bool archived, const std::string& actor_username);
  JsonValue delete_client(int64_t client_id, const std::string& actor_username);
  JsonValue delete_clients_without_documents(int archived_filter, const std::string& actor_username);
  JsonValue save_clients_order(const JsonValue& ordered_ids);

  // Multi-file numbers
  JsonValue add_client_file(int64_t client_id, const JsonValue& payload, const std::string& actor_username);
  JsonValue toggle_client_file_hidden(int64_t file_id, bool hidden, const std::string& actor_username);
  JsonValue promote_client_file(int64_t client_id, int64_t file_id, const std::string& actor_username);
  JsonValue delete_client_file(int64_t client_id, int64_t file_id, const std::string& actor_username);

  // Custom fields
  JsonValue list_custom_fields();
  JsonValue add_custom_field(const std::string& label, const std::string& actor_username);
  JsonValue delete_custom_field(const std::string& field_key, const std::string& actor_username);

  // Folders
  JsonValue list_client_folders(int64_t client_id, const std::string& actor_username = "");
  JsonValue add_folder(int64_t client_id, int64_t parent_id, int64_t file_id, const std::string& name, const std::string& actor_username);
  JsonValue rename_folder(int64_t folder_id, const std::string& new_name, const std::string& actor_username);
  JsonValue delete_folder(int64_t folder_id, const std::string& actor_username);
  JsonValue restore_default_folders(int64_t client_id, int64_t file_id, const std::string& actor_username);

  // Documents & 90-Day Recycle Bin
  JsonValue list_folder_documents(int64_t client_id, int64_t folder_id, const std::string& actor_username = "");
  JsonValue add_documents(int64_t client_id, int64_t folder_id, const std::string& title, const std::string& doc_date,
                          const std::string& year, const std::vector<std::string>& source_paths, const std::string& actor_username);
  JsonValue update_document(int64_t doc_id, const std::string& title, const std::string& doc_date,
                            const std::string& year, int64_t folder_id, const std::string& actor_username);
  JsonValue move_document(int64_t doc_id, int64_t target_folder_id, const std::string& actor_username);
  JsonValue delete_document(int64_t doc_id, const std::string& actor_username);
  JsonValue search_documents(const std::string& query, const std::string& actor_username);
  std::string resolve_doc_abs_path(int64_t doc_id);
  bool can_actor_access_doc(int64_t doc_id, const std::string& actor_username);

  int purge_expired_trash();
  JsonValue list_trash(const std::string& actor_username);
  JsonValue restore_document(int64_t doc_id, const std::string& actor_username);
  JsonValue purge_document_forever(int64_t doc_id, const std::string& actor_username);
  JsonValue empty_trash(const std::string& actor_username);

  // Portals & Reminders & Client Reports
  JsonValue list_client_portals(int64_t client_id, const std::string& actor_username = "");
  JsonValue save_client_portal(int64_t client_id, const JsonValue& payload, const std::string& actor_username);
  JsonValue list_client_reports(int64_t client_id, const std::string& category = "", const std::string& actor_username = "");
  JsonValue add_client_report(int64_t client_id, const JsonValue& payload, const std::string& actor_username);
  JsonValue update_client_report(int64_t report_id, const JsonValue& payload, const std::string& actor_username);
  JsonValue delete_client_report(int64_t report_id, const std::string& actor_username);
  JsonValue list_reminders(int64_t client_id);
  JsonValue list_upcoming_reminders(const std::string& actor_username = "");
  JsonValue add_reminder(int64_t client_id, const std::string& title, const std::string& due_date, const std::string& actor_username);
  JsonValue toggle_reminder(int64_t reminder_id, bool done, const std::string& actor_username);
  JsonValue delete_reminder(int64_t reminder_id, const std::string& actor_username);

  // Users & RBAC
  JsonValue list_users();
  JsonValue add_user(const JsonValue& payload, const std::string& actor_username);
  JsonValue update_user(int64_t user_id, const JsonValue& payload, const std::string& actor_username);
  JsonValue set_user_active(int64_t user_id, bool active, const std::string& actor_username);
  JsonValue delete_user(int64_t user_id, const std::string& actor_username);

  // Audit & Backup & Excel/CSV
  JsonValue list_audit_log(const std::string& filter_user, const std::string& filter_query);
  JsonValue poll_activity_notifications(int64_t since_id, const std::string& actor_username);
  JsonValue create_backup(const std::string& dest_file, const std::string& actor_username);
  JsonValue restore_backup(const std::string& backup_file, const std::string& actor_username);
  JsonValue save_backup_config(bool enabled, int interval_days, const std::string& folder, const std::string& actor_username);
  JsonValue run_auto_backup_if_due(bool force, const std::string& actor_username);
  JsonValue import_clients_sheet(const std::string& file_path, const std::string& actor_username, bool default_archived = false);
  JsonValue export_clients_template_xlsx(const std::string& dest_xlsx_path);
  JsonValue export_clients_xlsx(const std::string& dest_xlsx_path, const std::string& actor_username = "");
  JsonValue import_clients_csv(const std::string& csv_path, const std::string& actor_username, bool default_archived = false);
  JsonValue export_clients_csv(const std::string& dest_csv_path, const std::string& actor_username = "");

  std::string app_dir() const { return app_dir_; }
  std::string archive_dir() const { return archive_dir_; }

  // True (and err filled) when a restricted user tries to touch a file / folder / document
  // of a client that he has no permission on (main / sub file level).
  void invalidate_scope_cache();
  bool file_scope_denied(const std::string& actor_username, const std::string& method, const JsonValue& params, std::string& err);

private:
  // File-level (main/sub file) restrictions for users limited to selected clients.
  std::set<int64_t> denied_file_ids(const std::string& actor_username);
  std::set<int64_t> denied_folder_ids(const std::string& actor_username);
  std::set<int64_t> compute_denied_file_ids_uncached(const std::string& actor_username);
  std::set<int64_t> compute_denied_folder_ids_uncached(const std::set<int64_t>& denied_files);
  bool is_client_file_restricted(int64_t client_id, const std::string& actor_username);
  bool can_actor_access_client(int64_t client_id, const std::string& actor_username);
  bool can_actor_access_file(int64_t client_id, int64_t file_id, const std::string& actor_username);
  bool can_actor_access_folder(int64_t client_id, int64_t folder_id, const std::string& actor_username);
  struct ScopeCacheEntry {
    std::chrono::steady_clock::time_point at;
    std::set<int64_t> denied_files;
    std::set<int64_t> denied_folders;
    bool folders_ready = false;
  };
  std::unordered_map<std::string, ScopeCacheEntry> scope_cache_;
  int64_t last_scope_sync_ver_ = 0;
  std::mutex scope_cache_mu_;
  struct Impl;
  std::unique_ptr<Impl> impl_;
  mutable std::recursive_mutex mu_;

  std::string app_dir_;
  std::string data_dir_;
  std::string db_path_;
  std::string archive_dir_;
  std::string backend_ = "sqlite";
  PgConfig pg_cfg_;
  AutoBackupConfig auto_backup_cfg_;
  bool bulk_batch_ = false;

  bool is_pg() const { return backend_ == "postgres"; }
  std::string config_file_path() const;
  std::string ui_prefs_file_path() const;
  std::string login_prefs_file_path() const;
  void load_office_config();
  bool save_office_config() const;
  bool ensure_schema(std::string& err_out);
  void ensure_file_default_folders(int64_t client_id, int64_t file_id, bool is_primary_file, bool is_vat = false, bool is_withholding = false);
  void ensure_client_default_folders(int64_t client_id, bool is_vat, bool is_withholding);
  int64_t get_or_create_folder(int64_t client_id, int64_t parent_id, int64_t file_id, const std::string& name);
  void bump_sync();
  void log_action(const std::string& username, const std::string& action, const std::string& details);
  bool begin_tx();
  void commit_tx();
  void rollback_tx();

  bool exec_sql(const std::string& sql, const std::vector<DbParam>& params = {}, std::string* err = nullptr);
  int64_t insert_returning_id(const std::string& sql, const std::vector<DbParam>& params = {}, std::string* err = nullptr);
  DbRows query_rows(const std::string& sql, const std::vector<DbParam>& params = {}, std::string* err = nullptr);
};

} // namespace clienix::db
