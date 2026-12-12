#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <objbase.h>
#include <shellapi.h>
#include <winspool.h>
#include <shlobj.h>
#include <wrl.h>
#include <WebView2.h>

#include "db_engine.hpp"
#include "json.hpp"
#include "license.hpp"
#include "updater.hpp"

#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "winspool.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "winhttp.lib")

namespace fs = std::filesystem;
using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT WM_CLIENIX_ASYNC_RESULT = WM_APP + 101;
constexpr UINT WM_CLIENIX_SHELL_OP = WM_APP + 102;
constexpr UINT_PTR TIMER_AUTOBACKUP = 102;
constexpr UINT_PTR TIMER_UPDATE_CHECK = 103;
constexpr UINT_PTR TIMER_STARTUP_BACKUP = 104;
constexpr int IDI_CLIENIX_ICON = 101;
constexpr COLORREF CLIENIX_BOOT_BG = RGB(7, 25, 52);

struct PendingShellOp {
  std::string id;
  std::string method;
  std::string abs_path;
  std::string printer;
};

std::wstring utf8_to_wide(const std::string& s) {
  if (s.empty()) return L"";
  int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
  if (len <= 0) return L"";
  std::wstring out(static_cast<size_t>(len - 1), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, out.data(), len);
  return out;
}

std::string wide_to_utf8(const std::wstring& w) {
  if (w.empty()) return "";
  int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
  if (len <= 0) return "";
  std::string out(static_cast<size_t>(len - 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, out.data(), len, nullptr, nullptr);
  return out;
}

std::string get_exe_dir_utf8() {
  wchar_t buf[MAX_PATH]{};
  GetModuleFileNameW(nullptr, buf, MAX_PATH);
  return wide_to_utf8(fs::path(buf).parent_path().wstring());
}

std::vector<std::string> win32_pick_files(HWND owner, const wchar_t* filter, bool multi) {
  std::vector<wchar_t> buffer(multi ? 65536 : 4096, L'\0');
  OPENFILENAMEW ofn{};
  ofn.lStructSize = sizeof(ofn);
  ofn.hwndOwner = owner;
  ofn.lpstrFilter = filter;
  ofn.lpstrFile = buffer.data();
  ofn.nMaxFile = static_cast<DWORD>(buffer.size());
  ofn.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | (multi ? OFN_ALLOWMULTISELECT : 0);

  std::vector<std::string> res;
  if (!GetOpenFileNameW(&ofn)) return res;

  const wchar_t* p = buffer.data();
  std::wstring first(p);
  p += first.size() + 1;
  if (*p == L'\0') {
    res.push_back(wide_to_utf8(first));
  } else {
    while (*p != L'\0') {
      std::wstring item(p);
      res.push_back(wide_to_utf8((fs::path(first) / item).wstring()));
      p += item.size() + 1;
    }
  }
  return res;
}

std::string win32_pick_save_file(HWND owner, const wchar_t* filter, const wchar_t* def_name, const wchar_t* def_ext) {
  wchar_t buffer[MAX_PATH]{};
  if (def_name) wcsncpy_s(buffer, def_name, MAX_PATH - 1);
  OPENFILENAMEW ofn{};
  ofn.lStructSize = sizeof(ofn);
  ofn.hwndOwner = owner;
  ofn.lpstrFilter = filter;
  ofn.lpstrFile = buffer;
  ofn.nMaxFile = MAX_PATH;
  ofn.lpstrDefExt = def_ext;
  ofn.Flags = OFN_EXPLORER | OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
  if (GetSaveFileNameW(&ofn)) return wide_to_utf8(buffer);
  return "";
}

std::string win32_pick_folder(HWND owner, const wchar_t* title = L"اختر مجلد البيانات المشترك (Archive)") {
  BROWSEINFOW bi{};
  bi.hwndOwner = owner;
  bi.lpszTitle = title;
  bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_USENEWUI;
  PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
  if (!pidl) return "";
  wchar_t path[MAX_PATH]{};
  std::string result;
  if (SHGetPathFromIDListW(pidl, path)) result = wide_to_utf8(path);
  CoTaskMemFree(pidl);
  return result;
}

clienix::JsonValue list_printers_json() {
  clienix::JsonValue arr = clienix::JsonValue::array();
  const DWORD flags = PRINTER_ENUM_LOCAL | PRINTER_ENUM_CONNECTIONS;
  DWORD needed = 0;
  DWORD returned = 0;
  EnumPrintersW(flags, nullptr, 4, nullptr, 0, &needed, &returned);
  if (needed > 0) {
    std::vector<BYTE> buf(needed);
    if (EnumPrintersW(flags, nullptr, 4, buf.data(), needed, &needed, &returned)) {
      auto* info = reinterpret_cast<PRINTER_INFO_4W*>(buf.data());
      for (DWORD i = 0; i < returned; ++i) {
        if (info[i].pPrinterName) {
          arr.as_array_mut().push_back(clienix::JsonValue(wide_to_utf8(info[i].pPrinterName)));
        }
      }
    }
  }
  std::string def_name;
  wchar_t def[512]{};
  DWORD def_len = 512;
  if (GetDefaultPrinterW(def, &def_len)) def_name = wide_to_utf8(def);

  clienix::JsonValue out = clienix::JsonValue::object();
  out["ok"] = true;
  out["printers"] = arr;
  out["default"] = def_name;
  return out;
}

struct AppState {
  HWND hwnd = nullptr;
  ComPtr<ICoreWebView2Controller> controller;
  ComPtr<ICoreWebView2> webview;
  clienix::db::DbEngine db;
  bool web_ready = false;

  std::mutex user_mu;
  std::string active_user;

  std::mutex update_mu;
  clienix::JsonValue cached_update_json;
  bool has_cached_update = false;
  bool update_check_in_flight = false;

  std::mutex bg_mu;
  std::condition_variable bg_cv;
  std::queue<std::function<void()>> bg_tasks;
  bool bg_stopping = false;
  std::thread bg_worker;
  std::atomic<bool> shutting_down{false};

  std::string get_active_user() {
    std::lock_guard<std::mutex> lk(user_mu);
    return active_user;
  }

  void set_active_user(const std::string& u) {
    std::lock_guard<std::mutex> lk(user_mu);
    active_user = u;
  }

  void start_bg() {
    bg_worker = std::thread([this]() {
      while (true) {
        std::function<void()> task;
        {
          std::unique_lock<std::mutex> lk(bg_mu);
          bg_cv.wait(lk, [this]() { return bg_stopping || !bg_tasks.empty(); });
          if (bg_stopping && bg_tasks.empty()) return;
          task = std::move(bg_tasks.front());
          bg_tasks.pop();
        }
        if (task) task();
      }
    });
  }

  void stop_bg() {
    shutting_down.store(true);
    {
      std::lock_guard<std::mutex> lk(bg_mu);
      bg_stopping = true;
    }
    bg_cv.notify_all();
    if (bg_worker.joinable()) bg_worker.join();
  }

  void enqueue_bg(std::function<void()> fn) {
    {
      std::lock_guard<std::mutex> lk(bg_mu);
      if (bg_stopping) return;
      bg_tasks.push(std::move(fn));
    }
    bg_cv.notify_one();
  }

  void post_json_ui(const clienix::JsonValue& msg) {
    if (!webview || shutting_down.load()) return;
    std::wstring w = utf8_to_wide(msg.dump());
    webview->PostWebMessageAsJson(w.c_str());
  }

  void post_json_async(const clienix::JsonValue& msg, WPARAM wp = 0) {
    if (shutting_down.load() || !hwnd) return;
    auto* heap_str = new std::string(msg.dump());
    if (!PostMessageW(hwnd, WM_CLIENIX_ASYNC_RESULT, wp, reinterpret_cast<LPARAM>(heap_str))) {
      delete heap_str;
    }
  }

  void sync_titlebar_theme(bool dark) {
    if (!hwnd) return;
    BOOL val = dark ? TRUE : FALSE;
    // DWMWA_USE_IMMERSIVE_DARK_MODE = 20
    DwmSetWindowAttribute(hwnd, 20, &val, sizeof(val));
  }
};

void trigger_background_update_check(AppState* state, const std::string& rpc_id = "");

clienix::JsonValue dispatch_bg_rpc(AppState& state,
                                   const std::string& method,
                                   const clienix::JsonValue& p,
                                   const std::string& picked_single,
                                   const std::vector<std::string>& picked_multi) {
  using namespace clienix;
  std::string actor = state.get_active_user();

  if (method == "login") {
    auto lic = licensing::evaluate_license();
    if (lic.enabled && !lic.valid) {
      return JsonValue(JsonObject{{"ok", false}, {"license_required", true}, {"error", lic.error}});
    }
    std::string user = p.get("username").as_string();
    std::string pass = p.get("password").as_string();
    bool remember = p.get("remember").as_bool(false);
    JsonValue res = state.db.verify_user(user, pass);
    if (res.get("ok").as_bool(false)) {
      state.set_active_user(res.get("user").get("username").as_string());
      state.db.save_login_prefs(remember, user, pass);
      bool need_check = false;
      {
        std::lock_guard<std::mutex> lk(state.update_mu);
        if (state.has_cached_update) {
          res["update_info"] = state.cached_update_json;
        } else {
          need_check = true;
        }
      }
      if (need_check) trigger_background_update_check(&state);
    }
    return res;
  }

  if (method == "heartbeat") {
    if (actor.empty()) return JsonValue(JsonObject{{"ok", false}});
    state.db.update_user_presence(actor, true);
    return state.db.check_user_status(actor);
  }

  if (method == "test_postgres" || method == "save_db_config" || method == "migrate_sqlite") {
    if (!actor.empty() && !state.db.is_admin_user(actor)) {
      return JsonValue(JsonObject{{"ok", false}, {"error", "إعدادات الشبكة و PostgreSQL متاحة للمدير العام فقط."}});
    }
    db::PgConfig cfg;
    cfg.host = p.get("host").as_string("127.0.0.1");
    cfg.port = static_cast<int>(p.get("port").as_int(5432));
    cfg.dbname = p.get("dbname").as_string("clienix");
    cfg.user = p.get("user").as_string("clienix_app");
    cfg.password = p.get("password").as_string("");
    cfg.sslmode = p.get("sslmode").as_string("prefer");

    if (method == "test_postgres") {
      std::string msg;
      bool ok = state.db.test_postgres(cfg, msg);
      return JsonValue(JsonObject{{"ok", ok}, {"message", msg}});
    }
    if (method == "save_db_config") {
      std::string err;
      bool ok = state.db.set_db_config(p.get("backend").as_string("sqlite"), cfg, p.get("data_dir").as_string(), err);
      JsonValue out = JsonValue::object();
      out["ok"] = ok;
      out["error"] = err;
      if (ok) out["runtime"] = state.db.get_runtime_info();
      return out;
    }
    if (method == "migrate_sqlite") {
      std::string summary;
      bool ok = state.db.migrate_sqlite_to_postgres(picked_single, cfg, summary);
      return JsonValue(JsonObject{{"ok", ok}, {"message", summary}});
    }
  }

  // Clients
  if (method == "list_clients") return state.db.list_clients(p.get("archived").as_bool(false), actor);
  if (method == "get_client_details") return state.db.get_client_details(p.get("client_id").as_int());
  if (method == "add_client") return state.db.add_client(p, actor);
  if (method == "update_client") return state.db.update_client(p.get("client_id").as_int(), p, actor);
  if (method == "set_client_archived") return state.db.set_client_archived(p.get("client_id").as_int(), p.get("archived").as_bool(), actor);
  if (method == "delete_client") return state.db.delete_client(p.get("client_id").as_int(), actor);
  if (method == "save_clients_order") return state.db.save_clients_order(p.get("ids"));
  if (method == "add_client_file") return state.db.add_client_file(p.get("client_id").as_int(), p, actor);
  if (method == "toggle_file_hidden") return state.db.toggle_client_file_hidden(p.get("file_id").as_int(), p.get("hidden").as_bool(), actor);
  if (method == "promote_client_file") return state.db.promote_client_file(p.get("client_id").as_int(), p.get("file_id").as_int(), actor);
  if (method == "delete_client_file") return state.db.delete_client_file(p.get("client_id").as_int(), p.get("file_id").as_int(), actor);

  // Custom fields
  if (method == "list_custom_fields") return state.db.list_custom_fields();
  if (method == "add_custom_field") return state.db.add_custom_field(p.get("label").as_string(), actor);
  if (method == "delete_custom_field") return state.db.delete_custom_field(p.get("field_key").as_string(), actor);

  // Folders
  if (method == "list_folders") return state.db.list_client_folders(p.get("client_id").as_int());
  if (method == "add_folder") return state.db.add_folder(p.get("client_id").as_int(), p.get("parent_id").as_int(0), p.get("file_id").as_int(0), p.get("folder_name").as_string(), actor);
  if (method == "rename_folder") return state.db.rename_folder(p.get("folder_id").as_int(), p.get("folder_name").as_string(), actor);
  if (method == "delete_folder") return state.db.delete_folder(p.get("folder_id").as_int(), actor);
  if (method == "restore_default_folders") return state.db.restore_default_folders(p.get("client_id").as_int(), p.get("file_id").as_int(0), actor);

  // Documents & 90-Day Recycle Bin
  if (method == "list_documents") return state.db.list_folder_documents(p.get("client_id").as_int(), p.get("folder_id").as_int(0));
  if (method == "pick_and_add_documents") {
    return state.db.add_documents(p.get("client_id").as_int(), p.get("folder_id").as_int(0), p.get("doc_title").as_string(),
                                  p.get("doc_date").as_string(), p.get("doc_year").as_string("2026"), picked_multi, actor);
  }
  if (method == "update_document") {
    return state.db.update_document(p.get("doc_id").as_int(), p.get("doc_title").as_string(), p.get("doc_date").as_string(),
                                    p.get("doc_year").as_string(), p.get("folder_id").as_int(0), actor);
  }
  if (method == "move_document") return state.db.move_document(p.get("doc_id").as_int(), p.get("folder_id").as_int(0), actor);
  if (method == "delete_document") return state.db.delete_document(p.get("doc_id").as_int(), actor);
  if (method == "list_trash") return state.db.list_trash(actor);
  if (method == "restore_document") return state.db.restore_document(p.get("doc_id").as_int(), actor);
  if (method == "purge_document") return state.db.purge_document_forever(p.get("doc_id").as_int(), actor);
  if (method == "empty_trash") return state.db.empty_trash(actor);
  if (method == "search_documents") return state.db.search_documents(p.get("query").as_string(), actor);
  if (method == "list_printers") return list_printers_json();

  // Portals & Client Reports & Reminders
  if (method == "list_portals") return state.db.list_client_portals(p.get("client_id").as_int());
  if (method == "save_portal") return state.db.save_client_portal(p.get("client_id").as_int(), p, actor);
  if (method == "list_client_reports") return state.db.list_client_reports(p.get("client_id").as_int(), p.get("category").as_string());
  if (method == "add_client_report") return state.db.add_client_report(p.get("client_id").as_int(), p, actor);
  if (method == "update_client_report") return state.db.update_client_report(p.get("report_id").as_int(), p, actor);
  if (method == "delete_client_report") return state.db.delete_client_report(p.get("report_id").as_int(), actor);
  if (method == "list_reminders") return state.db.list_reminders(p.get("client_id").as_int());
  if (method == "list_upcoming_reminders") return state.db.list_upcoming_reminders(actor);
  if (method == "add_reminder") return state.db.add_reminder(p.get("client_id").as_int(), p.get("title").as_string(), p.get("due_date").as_string(), actor);
  if (method == "toggle_reminder") return state.db.toggle_reminder(p.get("reminder_id").as_int(), p.get("done").as_bool(), actor);
  if (method == "delete_reminder") return state.db.delete_reminder(p.get("reminder_id").as_int(), actor);

  // Users & Audit (Admin-only)
  if (method == "list_users" || method == "add_user" || method == "update_user" ||
      method == "set_user_active" || method == "delete_user" || method == "list_audit") {
    if (!state.db.is_admin_user(actor)) {
      return JsonValue(JsonObject{{"ok", false}, {"error", "هذه الصلاحية متاحة للمدير العام فقط."}});
    }
    if (method == "list_users") return state.db.list_users();
    if (method == "add_user") return state.db.add_user(p, actor);
    if (method == "update_user") return state.db.update_user(p.get("user_id").as_int(), p, actor);
    if (method == "set_user_active") return state.db.set_user_active(p.get("user_id").as_int(), p.get("active").as_bool(), actor);
    if (method == "delete_user") return state.db.delete_user(p.get("user_id").as_int(), actor);
    if (method == "list_audit") return state.db.list_audit_log(p.get("username").as_string("all"), p.get("query").as_string(""));
  }

  if (method == "create_backup") return state.db.create_backup(picked_single, actor);
  if (method == "restore_backup") return state.db.restore_backup(picked_single, actor);
  if (method == "save_backup_config") {
    return state.db.save_backup_config(
      p.get("enabled").as_bool(false),
      static_cast<int>(p.get("interval_days").as_int(7)),
      p.get("folder").as_string(),
      actor);
  }
  if (method == "run_backup_now") return state.db.run_auto_backup_if_due(true, actor);
  if (method == "export_clients_csv") return state.db.export_clients_csv(picked_single);
  if (method == "export_clients_xlsx") return state.db.export_clients_xlsx(picked_single);
  if (method == "import_clients_csv" || method == "import_clients_sheet") {
    return state.db.import_clients_sheet(picked_single, actor);
  }
  if (method == "download_clients_template") return state.db.export_clients_template_xlsx(picked_single);

  return JsonValue(JsonObject{{"ok", false}, {"error", "أمر غير معروف."}});
}

void trigger_background_update_check(AppState* state, const std::string& rpc_id) {
  if (!state || state->shutting_down.load()) return;
  {
    std::lock_guard<std::mutex> lk(state->update_mu);
    if (rpc_id.empty() && state->update_check_in_flight) return;
    if (rpc_id.empty()) state->update_check_in_flight = true;
  }
  std::thread([state, rpc_id]() {
    auto info = clienix::updater::check_online_release();
    clienix::JsonValue safe = clienix::updater::release_info_to_safe_ui_json(info);
    {
      std::lock_guard<std::mutex> lk(state->update_mu);
      if (info.ok) {
        state->cached_update_json = safe;
        state->has_cached_update = true;
      }
      if (rpc_id.empty()) state->update_check_in_flight = false;
    }
    clienix::JsonValue msg = clienix::JsonValue::object();
    if (rpc_id.empty()) {
      msg["event"] = "update_status";
      msg["data"] = safe;
    } else {
      msg["id"] = rpc_id;
      msg["result"] = safe;
    }
    state->post_json_async(msg);
  }).detach();
}

void trigger_background_update_install(AppState* state, const std::string& rpc_id) {
  std::string install_dir = state->db.app_dir();
  std::thread([state, rpc_id, install_dir]() {
    std::string err;
    bool started = clienix::updater::download_and_run_silent_installer(install_dir, err);
    clienix::JsonValue msg = clienix::JsonValue::object();
    msg["id"] = rpc_id;
    msg["result"] = clienix::JsonValue(clienix::JsonObject{{"ok", started}, {"error", err}, {"restarting", started}});
    state->post_json_async(msg, started ? 1 : 0);
  }).detach();
}

void paint_boot_backdrop(HWND hwnd, HDC hdc) {
  RECT rc{};
  GetClientRect(hwnd, &rc);
  HBRUSH br = CreateSolidBrush(CLIENIX_BOOT_BG);
  FillRect(hdc, &rc, br);
  DeleteObject(br);

  SetBkMode(hdc, TRANSPARENT);
  SetTextColor(hdc, RGB(186, 230, 253));
  HFONT font = CreateFontW(28, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                           OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                           DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
  HFONT old = static_cast<HFONT>(SelectObject(hdc, font));
  DrawTextW(hdc, L"CLIENIX", -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
  SelectObject(hdc, old);
  DeleteObject(font);
}

LRESULT CALLBACK WindowProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
  auto* state = reinterpret_cast<AppState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
  switch (uMsg) {
    case WM_ERASEBKGND:
      if (state && !state->web_ready) {
        return 1;
      }
      break;
    case WM_PAINT:
      if (state && !state->web_ready) {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        paint_boot_backdrop(hwnd, hdc);
        EndPaint(hwnd, &ps);
        return 0;
      }
      break;
    case WM_SIZE:
      if (state && state->controller) {
        RECT bounds{};
        GetClientRect(hwnd, &bounds);
        state->controller->put_Bounds(bounds);
      }
      return 0;
    case WM_CLIENIX_ASYNC_RESULT: {
      std::unique_ptr<std::string> payload(reinterpret_cast<std::string*>(lParam));
      if (state && state->webview && payload && !state->shutting_down.load()) {
        std::wstring w = utf8_to_wide(*payload);
        state->webview->PostWebMessageAsJson(w.c_str());
      }
      if (wParam == 1) {
        SetTimer(hwnd, 99, 600, nullptr);
      }
      return 0;
    }
    case WM_CLIENIX_SHELL_OP: {
      std::unique_ptr<PendingShellOp> op(reinterpret_cast<PendingShellOp*>(lParam));
      if (state && op && !state->shutting_down.load()) {
        clienix::JsonValue res;
        if (op->abs_path.empty() || !fs::exists(fs::path(utf8_to_wide(op->abs_path)))) {
          res = clienix::JsonValue(clienix::JsonObject{{"ok", false}, {"error", "الملف غير موجود على القرص."}});
        } else {
          std::wstring wpath = utf8_to_wide(op->abs_path);
          HINSTANCE rc = nullptr;
          std::string fail_msg = "تعذر فتح الملف. تأكد من وجود برنامج يفتح هذا النوع من الملفات.";
          if (op->method == "open_document") {
            rc = ShellExecuteW(hwnd, L"open", wpath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
          } else if (op->method == "print_document") {
            fail_msg = "تعذرت الطباعة المباشرة لهذا النوع من الملفات. افتح الملف واطبع منه.";
            if (op->printer.empty()) {
              rc = ShellExecuteW(hwnd, L"print", wpath.c_str(), nullptr, nullptr, SW_HIDE);
            } else {
              std::wstring params = L"\"" + utf8_to_wide(op->printer) + L"\"";
              rc = ShellExecuteW(hwnd, L"printto", wpath.c_str(), params.c_str(), nullptr, SW_HIDE);
            }
          } else {
            std::wstring arg = L"/select,\"" + wpath + L"\"";
            rc = ShellExecuteW(hwnd, L"open", L"explorer.exe", arg.c_str(), nullptr, SW_SHOWNORMAL);
          }
          if (reinterpret_cast<INT_PTR>(rc) <= 32) {
            res = clienix::JsonValue(clienix::JsonObject{{"ok", false}, {"error", fail_msg}});
          } else {
            res = clienix::JsonValue(clienix::JsonObject{{"ok", true}});
          }
        }
        clienix::JsonValue reply = clienix::JsonValue::object();
        reply["id"] = op->id;
        reply["result"] = res;
        state->post_json_ui(reply);
      }
      return 0;
    }
    case WM_TIMER:
      if (wParam == 99) {
        KillTimer(hwnd, 99);
        PostQuitMessage(0);
      } else if (wParam == TIMER_STARTUP_BACKUP && state) {
        KillTimer(hwnd, TIMER_STARTUP_BACKUP);
        std::string actor = state->get_active_user();
        state->enqueue_bg([state, actor]() {
          state->db.run_auto_backup_if_due(false, actor.empty() ? "system" : actor);
        });
      } else if (wParam == TIMER_AUTOBACKUP && state) {
        std::string actor = state->get_active_user();
        state->enqueue_bg([state, actor]() {
          state->db.run_auto_backup_if_due(false, actor.empty() ? "system" : actor);
        });
      } else if (wParam == TIMER_UPDATE_CHECK && state) {
        trigger_background_update_check(state);
      }
      return 0;
    case WM_DESTROY: {
      KillTimer(hwnd, TIMER_STARTUP_BACKUP);
      KillTimer(hwnd, TIMER_AUTOBACKUP);
      KillTimer(hwnd, TIMER_UPDATE_CHECK);
      if (state) {
        state->stop_bg();
        std::string actor = state->get_active_user();
        if (!actor.empty()) {
          state->db.update_user_presence(actor, false);
        }
      }
      PostQuitMessage(0);
      return 0;
    }
  }
  return DefWindowProcW(hwnd, uMsg, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int nCmdShow) {
  CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

  AppState state;
  std::string app_dir = get_exe_dir_utf8();
  std::string db_err;
  if (!state.db.init_runtime(app_dir, db_err)) {
    MessageBoxW(nullptr, utf8_to_wide("تعذر تهيئة قاعدة البيانات: " + db_err).c_str(), L"CLIENIX", MB_ICONERROR);
  }
  std::string theme = state.db.get_ui_prefs().get("theme").as_string("light");
  state.start_bg();

  HBRUSH bg_brush = CreateSolidBrush(CLIENIX_BOOT_BG);

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = WindowProc;
  wc.hInstance = hInstance;
  wc.lpszClassName = L"CLIENIX_MAIN_WND";
  wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
  wc.hbrBackground = bg_brush;
  wc.hIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(IDI_CLIENIX_ICON));
  wc.hIconSm = LoadIconW(hInstance, MAKEINTRESOURCEW(IDI_CLIENIX_ICON));
  RegisterClassExW(&wc);

  HWND hwnd = CreateWindowExW(
    WS_EX_APPWINDOW, L"CLIENIX_MAIN_WND",
    L"CLIENIX — Client Management System",
    WS_OVERLAPPEDWINDOW,
    CW_USEDEFAULT, CW_USEDEFAULT, 1340, 840,
    nullptr, nullptr, hInstance, nullptr);

  state.hwnd = hwnd;
  SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state));
  SetTimer(hwnd, TIMER_STARTUP_BACKUP, 4000, nullptr);
  SetTimer(hwnd, TIMER_AUTOBACKUP, 30 * 60 * 1000, nullptr);
  SetTimer(hwnd, TIMER_UPDATE_CHECK, 2 * 60 * 60 * 1000, nullptr);

  state.sync_titlebar_theme(theme == "dark");

  ShowWindow(hwnd, nCmdShow == SW_HIDE ? SW_SHOWNORMAL : nCmdShow);
  UpdateWindow(hwnd);

  std::wstring user_data_folder = utf8_to_wide((fs::path(app_dir) / "webview_cache").string());
  CreateCoreWebView2EnvironmentWithOptions(
    nullptr, user_data_folder.c_str(), nullptr,
    Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
      [&state, app_dir](HRESULT, ICoreWebView2Environment* env) -> HRESULT {
        if (!env) return E_FAIL;
        return env->CreateCoreWebView2Controller(
          state.hwnd,
          Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
            [&state, app_dir](HRESULT, ICoreWebView2Controller* controller) -> HRESULT {
              if (!controller) return E_FAIL;
              state.controller = controller;
              state.controller->get_CoreWebView2(&state.webview);

              // Match WebView2 background to boot navy and hide until first NavigationCompleted to eliminate white flash
              ComPtr<ICoreWebView2Controller2> ctrl2;
              if (SUCCEEDED(state.controller.As(&ctrl2)) && ctrl2) {
                ctrl2->put_DefaultBackgroundColor(COREWEBVIEW2_COLOR{255, 7, 25, 52});
              }
              state.controller->put_IsVisible(FALSE);

              RECT bounds{};
              GetClientRect(state.hwnd, &bounds);
              state.controller->put_Bounds(bounds);

              ComPtr<ICoreWebView2Settings> settings;
              state.webview->get_Settings(&settings);
              if (settings) {
                settings->put_AreDefaultContextMenusEnabled(FALSE);
                settings->put_AreDevToolsEnabled(FALSE);
                settings->put_IsStatusBarEnabled(FALSE);
              }

              ComPtr<ICoreWebView2_3> webview3;
              if (SUCCEEDED(state.webview.As(&webview3))) {
                std::wstring ui_dir = utf8_to_wide((fs::path(app_dir) / "ui").string());
                webview3->SetVirtualHostNameToFolderMapping(
                  L"clienix.local", ui_dir.c_str(),
                  COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW);
              }

              state.webview->add_NavigationCompleted(
                Callback<ICoreWebView2NavigationCompletedEventHandler>(
                  [&state](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs*) -> HRESULT {
                    state.web_ready = true;
                    if (state.controller) state.controller->put_IsVisible(TRUE);
                    InvalidateRect(state.hwnd, nullptr, FALSE);
                    return S_OK;
                  }).Get(), nullptr);

              state.webview->add_WebMessageReceived(
                Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                  [&state](ICoreWebView2*, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                    LPWSTR raw = nullptr;
                    args->TryGetWebMessageAsString(&raw);
                    if (!raw) return S_OK;
                    std::string json_str = wide_to_utf8(raw);
                    CoTaskMemFree(raw);

                    bool ok = false;
                    clienix::JsonValue req = clienix::JsonValue::parse(json_str, &ok);
                    if (!ok || !req.is_object()) return S_OK;

                    std::string id = req.get("id").as_string();
                    std::string method = req.get("method").as_string();
                    clienix::JsonValue p = req.get("params");

                    if (method == "check_updates") {
                      trigger_background_update_check(&state, id);
                      return S_OK;
                    }
                    if (method == "install_update") {
                      trigger_background_update_install(&state, id);
                      return S_OK;
                    }

                    // Bootstrap & document path lookup run serialized on bg_worker so state.db stays single-thread-affine
                    if (method == "bootstrap") {
                      state.enqueue_bg([&state, id]() {
                        clienix::JsonValue out = clienix::JsonValue::object();
                        out["ok"] = true;
                        out["runtime"] = state.db.get_runtime_info();
                        out["ui_prefs"] = state.db.get_ui_prefs();
                        out["login_prefs"] = state.db.load_login_prefs();
                        out["licensing"] = clienix::licensing::license_status_json();
                        bool need_check = false;
                        {
                          std::lock_guard<std::mutex> lk(state.update_mu);
                          if (state.has_cached_update) out["update_info"] = state.cached_update_json;
                          else need_check = true;
                        }
                        if (need_check) trigger_background_update_check(&state);
                        clienix::JsonValue reply = clienix::JsonValue::object();
                        reply["id"] = id;
                        reply["result"] = out;
                        state.post_json_async(reply);
                      });
                      return S_OK;
                    }

                    if (method == "set_ui_theme") {
                      std::string t = p.get("theme").as_string("light");
                      bool dark = (t == "dark");
                      state.sync_titlebar_theme(dark);
                      state.enqueue_bg([&state, dark]() {
                        clienix::JsonValue prefs = state.db.get_ui_prefs();
                        prefs["theme"] = dark ? "dark" : "light";
                        state.db.save_ui_prefs(prefs);
                      });
                      clienix::JsonValue reply = clienix::JsonValue::object();
                      reply["id"] = id;
                      reply["result"] = clienix::JsonValue(clienix::JsonObject{{"ok", true}});
                      state.post_json_ui(reply);
                      return S_OK;
                    }

                    if (method == "save_ui_prefs") {
                      state.enqueue_bg([&state, p]() {
                        clienix::JsonValue prefs = state.db.get_ui_prefs();
                        if (p.is_object()) {
                          for (const auto& [k, v] : p.as_object()) prefs[k] = v;
                        }
                        state.db.save_ui_prefs(prefs);
                      });
                      clienix::JsonValue reply = clienix::JsonValue::object();
                      reply["id"] = id;
                      reply["result"] = clienix::JsonValue(clienix::JsonObject{{"ok", true}});
                      state.post_json_ui(reply);
                      return S_OK;
                    }

                    if (method == "logout") {
                      std::string prev = state.get_active_user();
                      state.set_active_user("");
                      if (!prev.empty()) {
                        state.enqueue_bg([&state, prev]() { state.db.update_user_presence(prev, false); });
                      }
                      clienix::JsonValue reply = clienix::JsonValue::object();
                      reply["id"] = id;
                      reply["result"] = clienix::JsonValue(clienix::JsonObject{{"ok", true}});
                      state.post_json_ui(reply);
                      return S_OK;
                    }

                    if (method == "activate_license") {
                      std::string err;
                      bool saved = clienix::licensing::save_license_key(p.get("key").as_string(), err);
                      clienix::JsonValue res = clienix::JsonValue::object();
                      res["ok"] = saved;
                      res["error"] = err;
                      res["licensing"] = clienix::licensing::license_status_json();
                      clienix::JsonValue reply = clienix::JsonValue::object();
                      reply["id"] = id;
                      reply["result"] = res;
                      state.post_json_ui(reply);
                      return S_OK;
                    }

                    if (method == "pick_data_dir") {
                      std::string dir = win32_pick_folder(state.hwnd);
                      clienix::JsonValue reply = clienix::JsonValue::object();
                      reply["id"] = id;
                      reply["result"] = clienix::JsonValue(clienix::JsonObject{{"ok", !dir.empty()}, {"path", dir}});
                      state.post_json_ui(reply);
                      return S_OK;
                    }

                    if (method == "pick_backup_dir") {
                      std::string dir = win32_pick_folder(state.hwnd, L"اختر مجلد حفظ النسخ الاحتياطي التلقائي");
                      clienix::JsonValue reply = clienix::JsonValue::object();
                      reply["id"] = id;
                      reply["result"] = clienix::JsonValue(clienix::JsonObject{{"ok", !dir.empty()}, {"path", dir}});
                      state.post_json_ui(reply);
                      return S_OK;
                    }

                    if (method == "open_document" || method == "print_document" || method == "reveal_document") {
                      int64_t doc_id = p.get("doc_id").as_int();
                      std::string printer = p.get("printer").as_string();
                      state.enqueue_bg([&state, id, method, doc_id, printer]() {
                        std::string abs = state.db.resolve_doc_abs_path(doc_id);
                        if (state.shutting_down.load() || !state.hwnd) return;
                        auto* op = new PendingShellOp{id, method, std::move(abs), printer};
                        if (!PostMessageW(state.hwnd, WM_CLIENIX_SHELL_OP, 0, reinterpret_cast<LPARAM>(op))) {
                          delete op;
                        }
                      });
                      return S_OK;
                    }

                    if (method == "export_clients_pdf") {
                      std::string dest = win32_pick_save_file(state.hwnd, L"PDF Document (*.pdf)\0*.pdf\0", L"CLIENIX_Clients.pdf", L"pdf");
                      if (dest.empty()) {
                        clienix::JsonValue reply = clienix::JsonValue::object();
                        reply["id"] = id;
                        reply["result"] = clienix::JsonValue(clienix::JsonObject{{"ok", false}, {"cancelled", true}});
                        state.post_json_ui(reply);
                        return S_OK;
                      }
                      ComPtr<ICoreWebView2_7> wv7;
                      if (FAILED(state.webview.As(&wv7)) || !wv7) {
                        clienix::JsonValue reply = clienix::JsonValue::object();
                        reply["id"] = id;
                        reply["result"] = clienix::JsonValue(clienix::JsonObject{{"ok", false}, {"error", "تصدير PDF يتطلب WebView2 حديث."}});
                        state.post_json_ui(reply);
                        return S_OK;
                      }
                      std::wstring wdest = utf8_to_wide(dest);
                      HRESULT phr = wv7->PrintToPdf(
                        wdest.c_str(), nullptr,
                        Callback<ICoreWebView2PrintToPdfCompletedHandler>(
                          [&state, id](HRESULT hr, BOOL isOk) -> HRESULT {
                            clienix::JsonValue reply = clienix::JsonValue::object();
                            reply["id"] = id;
                            bool good = SUCCEEDED(hr) && isOk == TRUE;
                            reply["result"] = clienix::JsonValue(clienix::JsonObject{
                              {"ok", good},
                              {"error", good ? "" : "تعذر إنشاء ملف PDF."}
                            });
                            state.post_json_ui(reply);
                            return S_OK;
                          }).Get());
                      if (FAILED(phr)) {
                        clienix::JsonValue reply = clienix::JsonValue::object();
                        reply["id"] = id;
                        reply["result"] = clienix::JsonValue(clienix::JsonObject{{"ok", false}, {"error", "تعذر بدء تصدير PDF."}});
                        state.post_json_ui(reply);
                      }
                      return S_OK;
                    }

                    // Win32 modal file pickers MUST run on the GUI thread first, then heavy work runs on bg_worker
                    std::string picked_single;
                    std::vector<std::string> picked_multi;
                    auto reply_cancelled = [&]() {
                      clienix::JsonValue reply = clienix::JsonValue::object();
                      reply["id"] = id;
                      reply["result"] = clienix::JsonValue(clienix::JsonObject{{"ok", false}, {"cancelled", true}});
                      state.post_json_ui(reply);
                    };

                    if (method == "migrate_sqlite") {
                      auto files = win32_pick_files(state.hwnd, L"SQLite Database (*.db)\0*.db\0All Files (*.*)\0*.*\0", false);
                      if (files.empty()) { reply_cancelled(); return S_OK; }
                      picked_single = files[0];
                    } else if (method == "pick_and_add_documents") {
                      picked_multi = win32_pick_files(state.hwnd, L"كل الملفات\0*.*\0المستندات الشائعة\0*.pdf;*.xlsx;*.xls;*.csv;*.docx;*.doc;*.txt;*.jpg;*.jpeg;*.png\0", true);
                      if (picked_multi.empty()) { reply_cancelled(); return S_OK; }
                    } else if (method == "create_backup") {
                      picked_single = win32_pick_save_file(state.hwnd, L"CLIENIX Full Backup (*.zip)\0*.zip\0", L"clienix_backup.zip", L"zip");
                      if (picked_single.empty()) { reply_cancelled(); return S_OK; }
                    } else if (method == "restore_backup") {
                      auto files = win32_pick_files(state.hwnd, L"CLIENIX Backup (*.zip;*.json)\0*.zip;*.json\0All Files (*.*)\0*.*\0", false);
                      if (files.empty()) { reply_cancelled(); return S_OK; }
                      picked_single = files[0];
                    } else if (method == "export_clients_csv") {
                      picked_single = win32_pick_save_file(state.hwnd, L"CSV Excel File (*.csv)\0*.csv\0", L"clienix_clients.csv", L"csv");
                      if (picked_single.empty()) { reply_cancelled(); return S_OK; }
                    } else if (method == "export_clients_xlsx") {
                      picked_single = win32_pick_save_file(state.hwnd, L"Excel Workbook (*.xlsx)\0*.xlsx\0", L"clienix_clients.xlsx", L"xlsx");
                      if (picked_single.empty()) { reply_cancelled(); return S_OK; }
                    } else if (method == "import_clients_csv" || method == "import_clients_sheet") {
                      auto files = win32_pick_files(state.hwnd, L"Excel & CSV (*.xlsx;*.csv)\0*.xlsx;*.csv\0All Files (*.*)\0*.*\0", false);
                      if (files.empty()) { reply_cancelled(); return S_OK; }
                      picked_single = files[0];
                    } else if (method == "download_clients_template") {
                      picked_single = win32_pick_save_file(state.hwnd, L"Excel Workbook (*.xlsx)\0*.xlsx\0", L"CLIENIX_Clients_Template.xlsx", L"xlsx");
                      if (picked_single.empty()) { reply_cancelled(); return S_OK; }
                    }

                    state.enqueue_bg([&state, id, method, p, picked_single, picked_multi]() {
                      clienix::JsonValue reply = clienix::JsonValue::object();
                      reply["id"] = id;
                      reply["result"] = dispatch_bg_rpc(state, method, p, picked_single, picked_multi);
                      state.post_json_async(reply);
                    });
                    return S_OK;
                  }).Get(), nullptr);

              state.webview->Navigate(L"https://clienix.local/app.html");
              return S_OK;
            }).Get());
      }).Get());

  MSG msg{};
  while (GetMessageW(&msg, nullptr, 0, 0)) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }

  state.stop_bg();
  state.db.shutdown();
  DeleteObject(bg_brush);
  CoUninitialize();
  return static_cast<int>(msg.wParam);
}
