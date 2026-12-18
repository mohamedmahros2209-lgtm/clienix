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
#include <objidl.h>
#include <shellapi.h>
#include <winspool.h>
#include <shlobj.h>
#include <gdiplus.h>
#include <wrl.h>
#include <WebView2.h>

#include "db_engine.hpp"
#include "json.hpp"
#include "license.hpp"
#include "updater.hpp"
#include "xlsx_compat.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdio>
#include <ctime>
#include <exception>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "winspool.lib")
#pragma comment(lib, "crypt32.lib")
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "gdiplus.lib")

namespace fs = std::filesystem;
using Microsoft::WRL::Callback;
using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT WM_CLIENIX_ASYNC_RESULT = WM_APP + 101;
constexpr UINT WM_CLIENIX_SHELL_OP = WM_APP + 102;
constexpr UINT WM_CLIENIX_TRAY = WM_APP + 105;
constexpr UINT WM_CLIENIX_SHOW_WINDOW = WM_APP + 106;
constexpr UINT ID_CLIENIX_TRAY_ICON = 1;
constexpr UINT IDM_TRAY_OPEN = 4001;
constexpr UINT IDM_TRAY_EXIT = 4002;
constexpr UINT_PTR TIMER_AUTOBACKUP = 102;
constexpr UINT_PTR TIMER_UPDATE_CHECK = 103;
constexpr UINT_PTR TIMER_STARTUP_BACKUP = 104;
constexpr int IDI_CLIENIX_ICON = 101;
constexpr COLORREF CLIENIX_BOOT_BG = RGB(7, 25, 52);

std::string encode_base64_bytes(const std::vector<uint8_t>& data) {
  static constexpr char kTbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  std::string out;
  out.reserve(((data.size() + 2) / 3) * 4);
  for (size_t i = 0; i < data.size(); i += 3) {
    uint32_t b0 = data[i];
    uint32_t b1 = (i + 1 < data.size()) ? data[i + 1] : 0;
    uint32_t b2 = (i + 2 < data.size()) ? data[i + 2] : 0;
    uint32_t tri = (b0 << 16) | (b1 << 8) | b2;
    out.push_back(kTbl[(tri >> 18) & 0x3F]);
    out.push_back(kTbl[(tri >> 12) & 0x3F]);
    out.push_back((i + 1 < data.size()) ? kTbl[(tri >> 6) & 0x3F] : '=');
    out.push_back((i + 2 < data.size()) ? kTbl[tri & 0x3F] : '=');
  }
  return out;
}

std::string to_lower_str(std::string s) {
  for (char& c : s) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  return s;
}

struct PendingShellOp {
  std::string id;
  std::string method;
  std::string abs_path;
  std::string printer;
  std::string duplex;
  std::string orientation;
  std::string paper_size;
  std::string stamp_text;
};

std::string build_mandatory_print_stamp_utf8(const std::string& actor) {
  std::time_t now = std::time(nullptr);
  std::tm t{};
  localtime_s(&t, &now);
  char dt[64]{};
  std::snprintf(dt, sizeof(dt), "%02d / %02d / %04d  |  %02d:%02d",
                t.tm_mday, t.tm_mon + 1, t.tm_year + 1900, t.tm_hour, t.tm_min);
  std::string u = actor.empty() ? "مستخدم" : actor;
  return "طبع بواسطة: " + u + "  |  " + std::string(dt);
}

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

fs::path path_from_utf8(const std::string& s) {
  return fs::path(utf8_to_wide(s));
}

std::string get_exe_dir_utf8() {
  std::wstring buf(4096, L'\0');
  DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
  if (len == 0 || len >= buf.size()) return "";
  buf.resize(len);
  return wide_to_utf8(fs::path(buf).parent_path().wstring());
}

fs::path get_local_clienix_dir(const fs::path& fallback_app_dir) {
  const wchar_t* local_app = _wgetenv(L"LOCALAPPDATA");
  if (local_app && *local_app) {
    return fs::path(local_app) / L"CLIENIX";
  }
  return fallback_app_dir;
}

fs::path get_startup_log_path() {
  const wchar_t* local_app = _wgetenv(L"LOCALAPPDATA");
  if (local_app && *local_app) {
    return fs::path(local_app) / L"CLIENIX" / L"startup.log";
  }
  return path_from_utf8(get_exe_dir_utf8()) / L"startup.log";
}

std::string format_hr_hex(HRESULT hr) {
  char buf[32]{};
  std::snprintf(buf, sizeof(buf), "0x%08lX", static_cast<unsigned long>(hr));
  return std::string(buf);
}

void append_startup_log(const std::string& msg) {
  try {
    fs::path log_path = get_startup_log_path();
    std::error_code ec;
    if (log_path.has_parent_path()) fs::create_directories(log_path.parent_path(), ec);
    std::time_t now = std::time(nullptr);
    std::tm tm_val{};
    localtime_s(&tm_val, &now);
    char ts[32]{};
    std::snprintf(ts, sizeof(ts), "%04d-%02d-%02d %02d:%02d:%02d",
                  tm_val.tm_year + 1900, tm_val.tm_mon + 1, tm_val.tm_mday,
                  tm_val.tm_hour, tm_val.tm_min, tm_val.tm_sec);
    std::string line = "[" + std::string(ts) + "] " + msg + "\r\n";

    DWORD create_disp = OPEN_ALWAYS;
    if (fs::exists(log_path, ec) && fs::file_size(log_path, ec) > 262144) {
      create_disp = CREATE_ALWAYS;
    }
    HANDLE hFile = CreateFileW(log_path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                               nullptr, create_disp, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile != INVALID_HANDLE_VALUE) {
      DWORD written = 0;
      WriteFile(hFile, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
      CloseHandle(hFile);
    }
  } catch (...) {
  }
}

void enable_dpi_awareness_safely() {
  HMODULE user32 = GetModuleHandleW(L"user32.dll");
  if (user32) {
    using SetDpiCtxFn = BOOL(WINAPI*)(HANDLE);
    auto fn = reinterpret_cast<SetDpiCtxFn>(GetProcAddress(user32, "SetProcessDpiAwarenessContext"));
    if (fn) {
      // DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 = (DPI_AWARENESS_CONTEXT)-4
      if (fn(reinterpret_cast<HANDLE>(static_cast<INT_PTR>(-4)))) return;
    }
    using SetDpiAwareFn = BOOL(WINAPI*)();
    auto fallback = reinterpret_cast<SetDpiAwareFn>(GetProcAddress(user32, "SetProcessDPIAware"));
    if (fallback) fallback();
  }
}

bool is_dir_writable_w(const fs::path& dir) {
  std::error_code ec;
  if (dir.empty()) return false;
  fs::create_directories(dir, ec);
  if (ec) return false;
  fs::path probe = dir / L".clienix_wv2_probe.tmp";
  HANDLE h = CreateFileW(probe.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  CloseHandle(h);
  return true;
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

bool copy_files_to_clipboard(HWND owner, const std::vector<std::wstring>& paths) {
  if (paths.empty()) return false;
  size_t chars = 1;  // final double-NUL
  for (const auto& pth : paths) chars += pth.size() + 1;
  const size_t bytes = sizeof(DROPFILES) + chars * sizeof(wchar_t);
  HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
  if (!h) return false;
  auto* df = static_cast<DROPFILES*>(GlobalLock(h));
  if (!df) { GlobalFree(h); return false; }
  df->pFiles = sizeof(DROPFILES);
  df->fWide = TRUE;
  wchar_t* dst = reinterpret_cast<wchar_t*>(reinterpret_cast<BYTE*>(df) + sizeof(DROPFILES));
  for (const auto& pth : paths) {
    memcpy(dst, pth.c_str(), (pth.size() + 1) * sizeof(wchar_t));
    dst += pth.size() + 1;
  }
  GlobalUnlock(h);

  bool opened = false;
  for (int attempt = 0; attempt < 10 && !opened; ++attempt) {
    opened = OpenClipboard(owner) != FALSE;
    if (!opened) Sleep(30);
  }
  if (!opened) { GlobalFree(h); return false; }
  EmptyClipboard();
  if (!SetClipboardData(CF_HDROP, h)) {
    GlobalFree(h);
    CloseClipboard();
    return false;
  }
  // "Copy" (not "Cut") so the original file stays where it is.
  const UINT fmt_effect = RegisterClipboardFormatW(L"Preferred DropEffect");
  if (fmt_effect) {
    HGLOBAL he = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
    if (he) {
      if (auto* eff = static_cast<DWORD*>(GlobalLock(he))) {
        *eff = 1;  // DROPEFFECT_COPY
        GlobalUnlock(he);
        if (!SetClipboardData(fmt_effect, he)) GlobalFree(he);
      } else {
        GlobalFree(he);
      }
    }
  }
  CloseClipboard();
  return true;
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
  ComPtr<ICoreWebView2Environment> webview_env;
  ComPtr<ICoreWebView2Controller> controller;
  ComPtr<ICoreWebView2> webview;
  clienix::db::DbEngine db;
  bool web_ready = false;

  std::mutex devmode_mu;
  std::unordered_map<std::string, std::vector<uint8_t>> printer_devmodes;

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
  std::atomic<bool> run_in_background{true};
  std::atomic<bool> force_quit{false};
  bool tray_added = false;
  bool tray_tip_shown = false;

  void add_tray_icon(HINSTANCE hInst) {
    if (!hwnd || tray_added) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = ID_CLIENIX_TRAY_ICON;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WM_CLIENIX_TRAY;
    nid.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(IDI_CLIENIX_ICON));
    wcsncpy_s(nid.szTip, L"CLIENIX — يعمل في الخلفية", _TRUNCATE);
    if (Shell_NotifyIconW(NIM_ADD, &nid)) {
      tray_added = true;
    }
  }

  void remove_tray_icon() {
    if (!hwnd || !tray_added) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = ID_CLIENIX_TRAY_ICON;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    tray_added = false;
  }

  void show_tray_balloon(const std::string& title, const std::string& msg) {
    if (!hwnd || !tray_added) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = ID_CLIENIX_TRAY_ICON;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO;
    wcsncpy_s(nid.szInfoTitle, utf8_to_wide(title).c_str(), _TRUNCATE);
    wcsncpy_s(nid.szInfo, utf8_to_wide(msg).c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
  }

  void restore_from_tray() {
    if (!hwnd) return;
    ShowWindow(hwnd, SW_SHOW);
    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
    SetForegroundWindow(hwnd);
    if (controller) {
      controller->put_IsVisible(TRUE);
      RECT bounds{};
      GetClientRect(hwnd, &bounds);
      controller->put_Bounds(bounds);
    }
  }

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

std::string resolve_target_printer_utf8(const std::string& requested) {
  if (!requested.empty()) return requested;
  wchar_t def[512]{};
  DWORD len = 512;
  if (GetDefaultPrinterW(def, &len)) return wide_to_utf8(def);
  return "";
}

void apply_print_opts_to_devmode(DEVMODEW* dm,
                                 const std::string& duplex,
                                 const std::string& orientation,
                                 const std::string& paper_size) {
  if (!dm) return;
  if (duplex == "simplex") {
    dm->dmFields |= DM_DUPLEX;
    dm->dmDuplex = DMDUP_SIMPLEX;
  } else if (duplex == "duplex_long") {
    dm->dmFields |= DM_DUPLEX;
    dm->dmDuplex = DMDUP_VERTICAL;
  } else if (duplex == "duplex_short") {
    dm->dmFields |= DM_DUPLEX;
    dm->dmDuplex = DMDUP_HORIZONTAL;
  }
  if (orientation == "landscape") {
    dm->dmFields |= DM_ORIENTATION;
    dm->dmOrientation = DMORIENT_LANDSCAPE;
  } else if (orientation == "portrait") {
    dm->dmFields |= DM_ORIENTATION;
    dm->dmOrientation = DMORIENT_PORTRAIT;
  }
  if (paper_size == "letter") {
    dm->dmFields |= DM_PAPERSIZE;
    dm->dmPaperSize = DMPAPER_LETTER;
  } else if (paper_size == "a5") {
    dm->dmFields |= DM_PAPERSIZE;
    dm->dmPaperSize = DMPAPER_A5;
  } else if (paper_size == "a4") {
    dm->dmFields |= DM_PAPERSIZE;
    dm->dmPaperSize = DMPAPER_A4;
  }
}

bool prepare_printer_devmode(AppState& state,
                             const std::string& printer_utf8,
                             const std::string& duplex,
                             const std::string& orientation,
                             const std::string& paper_size,
                             std::vector<uint8_t>& out_dm,
                             std::string& err_out) {
  out_dm.clear();
  std::wstring wprinter = utf8_to_wide(printer_utf8);
  if (wprinter.empty()) {
    err_out = "لا توجد طابعة محددة أو افتراضية على الجهاز.";
    return false;
  }
  HANDLE hPrinter = nullptr;
  if (!OpenPrinterW(const_cast<LPWSTR>(wprinter.c_str()), &hPrinter, nullptr) || !hPrinter) {
    err_out = "تعذر الاتصال بالطابعة: " + printer_utf8;
    return false;
  }
  LONG dm_bytes = DocumentPropertiesW(state.hwnd, hPrinter, const_cast<LPWSTR>(wprinter.c_str()), nullptr, nullptr, 0);
  if (dm_bytes <= 0) {
    ClosePrinter(hPrinter);
    err_out = "تعذر قراءة خصائص الطابعة.";
    return false;
  }
  out_dm.assign(static_cast<size_t>(dm_bytes), 0);
  bool loaded_cache = false;
  {
    std::lock_guard<std::mutex> lk(state.devmode_mu);
    auto it = state.printer_devmodes.find(printer_utf8);
    if (it != state.printer_devmodes.end() && it->second.size() == out_dm.size()) {
      out_dm = it->second;
      loaded_cache = true;
    }
  }
  auto* dm = reinterpret_cast<DEVMODEW*>(out_dm.data());
  if (!loaded_cache) {
    DocumentPropertiesW(state.hwnd, hPrinter, const_cast<LPWSTR>(wprinter.c_str()), dm, nullptr, DM_OUT_BUFFER);
  }
  apply_print_opts_to_devmode(dm, duplex, orientation, paper_size);
  DocumentPropertiesW(state.hwnd, hPrinter, const_cast<LPWSTR>(wprinter.c_str()), dm, dm, DM_IN_BUFFER | DM_OUT_BUFFER);
  ClosePrinter(hPrinter);
  return true;
}

bool configure_wv2_print_settings(AppState& state,
                                  const std::string& printer_utf8,
                                  const std::string& duplex,
                                  const std::string& orientation,
                                  const std::string& paper_size,
                                  const std::string& footer_stamp_utf8,
                                  ComPtr<ICoreWebView2PrintSettings>& out_settings,
                                  bool zero_margin = false,
                                  const std::string& margin_mode = "normal",
                                  double scale_factor = 1.0) {
  out_settings.Reset();
  ComPtr<ICoreWebView2Environment6> env6;
  if (!state.webview_env || FAILED(state.webview_env.As(&env6)) || !env6) return false;
  if (FAILED(env6->CreatePrintSettings(&out_settings)) || !out_settings) return false;

  if (orientation == "landscape") {
    out_settings->put_Orientation(COREWEBVIEW2_PRINT_ORIENTATION_LANDSCAPE);
  } else {
    out_settings->put_Orientation(COREWEBVIEW2_PRINT_ORIENTATION_PORTRAIT);
  }

  out_settings->put_ShouldPrintBackgrounds(TRUE);

  if (zero_margin) {
    // The page layout (margins) is built inside the HTML itself, so the engine adds none.
    out_settings->put_MarginTop(0.0);
    out_settings->put_MarginBottom(0.0);
    out_settings->put_MarginLeft(0.0);
    out_settings->put_MarginRight(0.0);
  } else if (margin_mode == "none") {
    out_settings->put_MarginTop(0.15);
    out_settings->put_MarginBottom(0.45);
    out_settings->put_MarginLeft(0.15);
    out_settings->put_MarginRight(0.15);
  } else if (margin_mode == "narrow") {
    out_settings->put_MarginTop(0.25);
    out_settings->put_MarginBottom(0.48);
    out_settings->put_MarginLeft(0.25);
    out_settings->put_MarginRight(0.25);
  } else {
    out_settings->put_MarginTop(0.42);
    out_settings->put_MarginBottom(0.54);
    out_settings->put_MarginLeft(0.38);
    out_settings->put_MarginRight(0.38);
  }

  if (!zero_margin && scale_factor >= 0.4 && scale_factor <= 2.0) {
    out_settings->put_ScaleFactor(scale_factor);
  }

  if (paper_size == "letter") {
    out_settings->put_PageWidth(8.5);
    out_settings->put_PageHeight(11.0);
  } else if (paper_size == "a5") {
    out_settings->put_PageWidth(5.8268);
    out_settings->put_PageHeight(8.2677);
  } else {
    out_settings->put_PageWidth(8.2677);
    out_settings->put_PageHeight(11.6929);
  }

  if (!footer_stamp_utf8.empty()) {
    out_settings->put_ShouldPrintHeaderAndFooter(TRUE);
    out_settings->put_HeaderTitle(L" ");
    out_settings->put_FooterUri(utf8_to_wide(footer_stamp_utf8).c_str());
  } else {
    out_settings->put_ShouldPrintHeaderAndFooter(FALSE);
  }

  ComPtr<ICoreWebView2PrintSettings2> ps2;
  if (SUCCEEDED(out_settings.As(&ps2)) && ps2) {
    if (!printer_utf8.empty()) {
      ps2->put_PrinterName(utf8_to_wide(printer_utf8).c_str());
    }
    if (duplex == "duplex_long") {
      ps2->put_Duplex(COREWEBVIEW2_PRINT_DUPLEX_TWO_SIDED_LONG_EDGE);
    } else if (duplex == "duplex_short") {
      ps2->put_Duplex(COREWEBVIEW2_PRINT_DUPLEX_TWO_SIDED_SHORT_EDGE);
    } else {
      ps2->put_Duplex(COREWEBVIEW2_PRINT_DUPLEX_ONE_SIDED);
    }
  }
  return true;
}

bool print_image_with_stamp_gdiplus(AppState& state,
                                    const std::wstring& image_path,
                                    const std::string& printer_utf8,
                                    const std::string& duplex,
                                    const std::string& orientation,
                                    const std::string& paper_size,
                                    const std::string& stamp_utf8,
                                    std::string& err_out) {
  std::vector<uint8_t> dm_buf;
  if (!prepare_printer_devmode(state, printer_utf8, duplex, orientation, paper_size, dm_buf, err_out)) {
    return false;
  }
  const auto* dm = reinterpret_cast<const DEVMODEW*>(dm_buf.data());
  std::wstring wprinter = utf8_to_wide(printer_utf8);
  HDC hdc = CreateDCW(L"WINSPOOL", wprinter.c_str(), nullptr, dm);
  if (!hdc) {
    err_out = "تعذر فتح سياق الطباعة للطابعة المحددة.";
    return false;
  }

  bool ok = false;
  {
    Gdiplus::Image img(image_path.c_str());
    if (img.GetLastStatus() != Gdiplus::Ok || img.GetWidth() == 0 || img.GetHeight() == 0) {
      DeleteDC(hdc);
      err_out = "تعذر قراءة ملف الصورة للطباعة.";
      return false;
    }

    DOCINFOW di{};
    di.cbSize = sizeof(di);
    di.lpszDocName = L"CLIENIX Document";
    if (StartDocW(hdc, &di) > 0) {
      if (StartPage(hdc) > 0) {
        int page_w = GetDeviceCaps(hdc, HORZRES);
        int page_h = GetDeviceCaps(hdc, VERTRES);
        int dpi_y = std::max(96, GetDeviceCaps(hdc, LOGPIXELSY));
        int dpi_x = std::max(96, GetDeviceCaps(hdc, LOGPIXELSX));
        int pad_x = std::max(24, dpi_x / 4);
        int stamp_reserve = std::max(60, dpi_y / 2);

        int avail_w = std::max(100, page_w - pad_x * 2);
        int avail_h = std::max(100, page_h - pad_x - stamp_reserve);
        double img_w = static_cast<double>(img.GetWidth());
        double img_h = static_cast<double>(img.GetHeight());
        double scale = std::min(static_cast<double>(avail_w) / img_w, static_cast<double>(avail_h) / img_h);
        int draw_w = std::max(1, static_cast<int>(img_w * scale));
        int draw_h = std::max(1, static_cast<int>(img_h * scale));
        int draw_x = (page_w - draw_w) / 2;
        int draw_y = std::max(pad_x / 2, (page_h - stamp_reserve - draw_h) / 2);

        {
          Gdiplus::Graphics g(hdc);
          g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
          g.DrawImage(&img, draw_x, draw_y, draw_w, draw_h);
        }

        // Draw mandatory bottom-left footer stamp cleanly onto printed page
        std::wstring wstamp = utf8_to_wide(stamp_utf8);
        int font_h = std::max(18, static_cast<int>((9.0 * dpi_y) / 72.0));
        HFONT stamp_font = CreateFontW(-font_h, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                       CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");
        HFONT old_font = static_cast<HFONT>(SelectObject(hdc, stamp_font));
        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(30, 41, 59));
        RECT stamp_rc{pad_x, page_h - stamp_reserve, page_w - pad_x, page_h - std::max(12, dpi_y / 8)};
        DrawTextW(hdc, wstamp.c_str(), -1, &stamp_rc, DT_LEFT | DT_BOTTOM | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(hdc, old_font);
        DeleteObject(stamp_font);

        EndPage(hdc);
        ok = true;
      }
      EndDoc(hdc);
    } else {
      err_out = "فشل بدء مستند الطباعة على الطابعة.";
    }
  }
  DeleteDC(hdc);
  return ok;
}

void print_pdf_offscreen_webview(AppState& state,
                                 const PendingShellOp& op,
                                 const std::string& printer_utf8,
                                 const std::string& stamp_utf8) {
  auto reply_err = [&state, id = op.id](const std::string& msg) {
    clienix::JsonValue reply = clienix::JsonValue::object();
    reply["id"] = id;
    reply["result"] = clienix::JsonValue(clienix::JsonObject{{"ok", false}, {"error", msg}});
    state.post_json_ui(reply);
  };
  auto reply_ok = [&state, id = op.id]() {
    clienix::JsonValue reply = clienix::JsonValue::object();
    reply["id"] = id;
    reply["result"] = clienix::JsonValue(clienix::JsonObject{{"ok", true}});
    state.post_json_ui(reply);
  };

  if (!state.webview_env || !state.hwnd) {
    // Fallback to ShellExecuteW if WebView2 environment unavailable
    std::wstring wpath = utf8_to_wide(op.abs_path);
    std::wstring params = L"\"" + utf8_to_wide(printer_utf8) + L"\"";
    HINSTANCE rc = printer_utf8.empty()
      ? ShellExecuteW(state.hwnd, L"print", wpath.c_str(), nullptr, nullptr, SW_HIDE)
      : ShellExecuteW(state.hwnd, L"printto", wpath.c_str(), params.c_str(), nullptr, SW_HIDE);
    if (reinterpret_cast<INT_PTR>(rc) > 32) reply_ok();
    else reply_err("تعذرت طباعة ملف PDF.");
    return;
  }

  std::string url_path = op.abs_path;
  for (char& ch : url_path) {
    if (ch == '\\') ch = '/';
  }
  std::wstring file_url = L"file:///" + utf8_to_wide(url_path);

  auto op_copy = std::make_shared<PendingShellOp>(op);
  state.webview_env->CreateCoreWebView2Controller(
    state.hwnd,
    Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
      [&state, op_copy, printer_utf8, stamp_utf8, file_url, reply_err, reply_ok](HRESULT hr, ICoreWebView2Controller* raw_ctrl) -> HRESULT {
        if (FAILED(hr) || !raw_ctrl) {
          reply_err("تعذر تهيئة طباعة ملف PDF.");
          return S_OK;
        }
        auto ctrl_holder = std::make_shared<ComPtr<ICoreWebView2Controller>>(raw_ctrl);
        (*ctrl_holder)->put_IsVisible(FALSE);
        RECT rc{0, 0, 794, 1123};
        (*ctrl_holder)->put_Bounds(rc);

        ComPtr<ICoreWebView2> wv;
        (*ctrl_holder)->get_CoreWebView2(&wv);
        if (!wv) {
          (*ctrl_holder)->Close();
          reply_err("تعذر تهيئة عرض ملف PDF للطباعة.");
          return S_OK;
        }

        auto printed_once = std::make_shared<bool>(false);
        wv->add_NavigationCompleted(
          Callback<ICoreWebView2NavigationCompletedEventHandler>(
            [&state, ctrl_holder, wv, op_copy, printer_utf8, stamp_utf8, printed_once, reply_err, reply_ok](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs* nav_args) -> HRESULT {
              if (*printed_once) return S_OK;
              *printed_once = true;
              BOOL nav_ok = TRUE;
              if (nav_args) nav_args->get_IsSuccess(&nav_ok);
              if (!nav_ok) {
                (*ctrl_holder)->Close();
                reply_err("تعذر تحميل ملف PDF للطباعة.");
                return S_OK;
              }
              ComPtr<ICoreWebView2_16> wv16;
              ComPtr<ICoreWebView2PrintSettings> psettings;
              if (FAILED(wv.As(&wv16)) || !wv16 ||
                  !configure_wv2_print_settings(state, printer_utf8, op_copy->duplex, op_copy->orientation, op_copy->paper_size, stamp_utf8, psettings)) {
                (*ctrl_holder)->Close();
                reply_err("يتطلب طباعة PDF بالخصائص تحديث Microsoft Edge WebView2.");
                return S_OK;
              }
              HRESULT phr = wv16->Print(
                psettings.Get(),
                Callback<ICoreWebView2PrintCompletedHandler>(
                  [ctrl_holder, reply_err, reply_ok](HRESULT print_hr, COREWEBVIEW2_PRINT_STATUS status) -> HRESULT {
                    (*ctrl_holder)->Close();
                    if (SUCCEEDED(print_hr) && status == COREWEBVIEW2_PRINT_STATUS_SUCCEEDED) {
                      reply_ok();
                    } else if (status == COREWEBVIEW2_PRINT_STATUS_PRINTER_UNAVAILABLE) {
                      reply_err("الطابعة المحددة غير متاحة حاليًا.");
                    } else {
                      reply_err("تعذرت طباعة ملف PDF على الطابعة المحددة.");
                    }
                    return S_OK;
                  }).Get());
              if (FAILED(phr)) {
                (*ctrl_holder)->Close();
                reply_err("فشل إرسال ملف PDF إلى الطابعة.");
              }
              return S_OK;
            }).Get(), nullptr);

        wv->Navigate(file_url.c_str());
        return S_OK;
      }).Get());
}

void trigger_background_update_check(AppState* state, const std::string& rpc_id = "");

clienix::JsonValue dispatch_bg_rpc(AppState& state,
                                   const std::string& method,
                                   const clienix::JsonValue& p,
                                   const std::string& picked_single,
                                   const std::vector<std::string>& picked_multi) {
  using namespace clienix;
  std::string actor = state.get_active_user();

  if (!actor.empty() && method != "login" && method != "heartbeat") {
    std::string scope_err;
    if (state.db.file_scope_denied(actor, method, p, scope_err)) {
      return JsonValue(JsonObject{{"ok", false}, {"error", scope_err}});
    }
  }

  if (method == "copy_document_to_clipboard") {
    int64_t share_doc_id = p.get("doc_id").as_int(0);
    if (!state.db.can_actor_access_doc(share_doc_id, actor)) {
      return JsonValue(JsonObject{{"ok", false}, {"error", "ليست لديك صلاحية مشاركة هذا المستند."}});
    }
    std::string abs_path = state.db.resolve_doc_abs_path(share_doc_id);
    if (abs_path.empty()) {
      return JsonValue(JsonObject{{"ok", false}, {"error", "الملف غير موجود على القرص."}});
    }
    std::wstring wpath = utf8_to_wide(abs_path);
    std::error_code ec_exists;
    if (!std::filesystem::exists(std::filesystem::path(wpath), ec_exists)) {
      return JsonValue(JsonObject{{"ok", false}, {"error", "الملف غير موجود على القرص."}});
    }
    if (!copy_files_to_clipboard(state.hwnd, {wpath})) {
      return JsonValue(JsonObject{{"ok", false}, {"error", "تعذر نسخ الملف للحافظة."}});
    }
    return JsonValue(JsonObject{{"ok", true}});
  }

  if (method == "open_external_url") {
    // Only WhatsApp links, Gmail compose, and mailto: are allowed, so the UI can never launch arbitrary programs.
    std::string url = p.get("url").as_string();
    const bool wa_link = url.rfind("https://wa.me/", 0) == 0 || url.rfind("https://api.whatsapp.com/", 0) == 0;
    const bool gmail_link = url.rfind("https://mail.google.com/mail/", 0) == 0;
    const bool mail_link = url.rfind("mailto:", 0) == 0;
    if ((!wa_link && !mail_link && !gmail_link) || url.size() > 7000) {
      return JsonValue(JsonObject{{"ok", false}, {"error", "رابط غير مسموح به."}});
    }
    std::wstring wurl = utf8_to_wide(url);
    HINSTANCE rc = ShellExecuteW(state.hwnd, L"open", wurl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (reinterpret_cast<INT_PTR>(rc) <= 32) {
      return JsonValue(JsonObject{{"ok", false}, {"error", mail_link
        ? "تعذر فتح برنامج البريد. تأكد من وجود برنامج بريد افتراضي على الجهاز."
        : "تعذر فتح الرابط. تأكد من وجود متصفح أو تطبيق واتساب على الجهاز."}});
    }
    return JsonValue(JsonObject{{"ok", true}});
  }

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
  if (method == "get_client_details") return state.db.get_client_details(p.get("client_id").as_int(), actor);
  if (method == "add_client") return state.db.add_client(p, actor);
  if (method == "update_client") return state.db.update_client(p.get("client_id").as_int(), p, actor);
  if (method == "set_client_archived") return state.db.set_client_archived(p.get("client_id").as_int(), p.get("archived").as_bool(), actor);
  if (method == "delete_client") return state.db.delete_client(p.get("client_id").as_int(), actor);
  if (method == "delete_empty_clients") {
    int arch = p.contains("archived") ? (p.get("archived").as_bool(false) ? 1 : 0) : -1;
    return state.db.delete_clients_without_documents(arch, actor);
  }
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
  if (method == "list_folders") return state.db.list_client_folders(p.get("client_id").as_int(), actor);
  if (method == "add_folder") return state.db.add_folder(p.get("client_id").as_int(), p.get("parent_id").as_int(0), p.get("file_id").as_int(0), p.get("folder_name").as_string(), actor);
  if (method == "rename_folder") return state.db.rename_folder(p.get("folder_id").as_int(), p.get("folder_name").as_string(), actor);
  if (method == "delete_folder") return state.db.delete_folder(p.get("folder_id").as_int(), actor);
  if (method == "restore_default_folders") return state.db.restore_default_folders(p.get("client_id").as_int(), p.get("file_id").as_int(0), actor);

  // Documents & 90-Day Recycle Bin
  if (method == "list_documents") return state.db.list_folder_documents(p.get("client_id").as_int(), p.get("folder_id").as_int(0), actor);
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
  if (method == "get_document_preview") {
    int64_t doc_id = p.get("doc_id").as_int(0);
    if (!state.db.can_actor_access_doc(doc_id, actor)) {
      return JsonValue(JsonObject{{"ok", false}, {"error", "ليست لديك صلاحية الاطلاع على هذا المستند."}});
    }
    std::string abs = state.db.resolve_doc_abs_path(doc_id);
    if (abs.empty()) {
      return JsonValue(JsonObject{{"ok", false}, {"error", "تعذر تحديد مسار المستند."}});
    }
    fs::path fp = path_from_utf8(abs);
    std::error_code ec;
    if (!fs::exists(fp, ec) || !fs::is_regular_file(fp, ec)) {
      return JsonValue(JsonObject{{"ok", false}, {"error", "الملف غير موجود على القرص."}});
    }
    uint64_t sz = fs::file_size(fp, ec);
    std::string ext = to_lower_str(wide_to_utf8(fp.extension().wstring()));
    std::string fname = wide_to_utf8(fp.filename().wstring());
    std::string mime;
    std::string kind = "external";
    if (ext == ".jpg" || ext == ".jpeg") { kind = "image"; mime = "image/jpeg"; }
    else if (ext == ".png") { kind = "image"; mime = "image/png"; }
    else if (ext == ".gif") { kind = "image"; mime = "image/gif"; }
    else if (ext == ".bmp") { kind = "image"; mime = "image/bmp"; }
    else if (ext == ".webp") { kind = "image"; mime = "image/webp"; }
    else if (ext == ".svg") { kind = "image"; mime = "image/svg+xml"; }
    else if (ext == ".pdf") { kind = "pdf"; mime = "application/pdf"; }
    else if (ext == ".xlsx" || ext == ".xls" || ext == ".xlsm" || ext == ".xlsb" ||
             ext == ".docx" || ext == ".doc" || ext == ".docm" || ext == ".rtf") {
      // Office files open and print in their original program (not rendered inside CLIENIX).
      kind = "external";
    }
    else if (ext == ".txt" || ext == ".csv" || ext == ".log" || ext == ".json" || ext == ".xml") {
      kind = "text";
      mime = "text/plain;charset=utf-8";
    }

    JsonValue out = JsonValue::object();
    out["ok"] = true;
    out["kind"] = kind;
    out["mime"] = mime;
    out["ext"] = ext;
    out["filename"] = fname;
    out["size_bytes"] = static_cast<int64_t>(sz);

    auto read_file_bytes = [&](std::vector<uint8_t>& buf) -> bool {
      HANDLE hf = CreateFileW(fp.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
      if (hf == INVALID_HANDLE_VALUE) return false;
      buf.assign(static_cast<size_t>(sz), 0);
      DWORD rd = 0;
      if (sz > 0) ReadFile(hf, buf.data(), static_cast<DWORD>(sz), &rd, nullptr);
      CloseHandle(hf);
      buf.resize(rd);
      return true;
    };

    if (kind == "text") {
      if (sz > 1024ULL * 1024ULL) {
        out["kind"] = "external";
        out["note"] = "الملف النصي كبير جدًا للمعاينة المباشرة.";
        return out;
      }
      std::vector<uint8_t> bytes;
      if (!read_file_bytes(bytes)) {
        return JsonValue(JsonObject{{"ok", false}, {"error", "تعذر قراءة الملف."}});
      }
      out["text"] = std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
      out["data_b64"] = encode_base64_bytes(bytes);
      return out;
    }

    if (kind == "image" || kind == "pdf") {
      if (sz > 20ULL * 1024ULL * 1024ULL) {
        out["kind"] = "external";
        out["note"] = "حجم الملف أكبر من 20 ميجابايت — يمكنك فتحه أو طباعته مباشرة.";
        return out;
      }
      std::vector<uint8_t> bytes;
      if (!read_file_bytes(bytes)) {
        return JsonValue(JsonObject{{"ok", false}, {"error", "تعذر قراءة الملف."}});
      }
      out["data_b64"] = encode_base64_bytes(bytes);
      return out;
    }
    return out;
  }

  // Portals & Client Reports & Reminders & Live Notifications
  if (method == "poll_notifications") return state.db.poll_activity_notifications(p.get("since_id").as_int(0), actor);
  if (method == "list_portals") return state.db.list_client_portals(p.get("client_id").as_int(), actor);
  if (method == "save_portal") return state.db.save_client_portal(p.get("client_id").as_int(), p, actor);
  if (method == "list_client_reports") return state.db.list_client_reports(p.get("client_id").as_int(), p.get("category").as_string(), actor);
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
  if (method == "export_clients_csv") return state.db.export_clients_csv(picked_single, actor);
  if (method == "export_clients_xlsx") return state.db.export_clients_xlsx(picked_single, actor);
  if (method == "import_clients_csv" || method == "import_clients_sheet") {
    return state.db.import_clients_sheet(picked_single, actor, p.get("archived").as_bool(false));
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
    if (started && state) state->force_quit.store(true);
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
          std::string ext = to_lower_str(wide_to_utf8(fs::path(wpath).extension().wstring()));
          if (op->method == "print_document") {
            std::string printer = resolve_target_printer_utf8(op->printer);
            std::string stamp = op->stamp_text.empty()
              ? build_mandatory_print_stamp_utf8(state->get_active_user())
              : op->stamp_text;

            if (ext == ".png" || ext == ".jpg" || ext == ".jpeg" || ext == ".bmp" || ext == ".gif" || ext == ".tif" || ext == ".tiff") {
              std::string perr;
              bool pok = print_image_with_stamp_gdiplus(*state, wpath, printer, op->duplex, op->orientation, op->paper_size, stamp, perr);
              res = pok
                ? clienix::JsonValue(clienix::JsonObject{{"ok", true}})
                : clienix::JsonValue(clienix::JsonObject{{"ok", false}, {"error", perr.empty() ? "تعذرت طباعة الصورة." : perr}});
            } else if (ext == ".pdf") {
              print_pdf_offscreen_webview(*state, *op, printer, stamp);
              return 0;
            } else {
              HINSTANCE rc = printer.empty()
                ? ShellExecuteW(hwnd, L"print", wpath.c_str(), nullptr, nullptr, SW_HIDE)
                : ShellExecuteW(hwnd, L"printto", wpath.c_str(), (L"\"" + utf8_to_wide(printer) + L"\"").c_str(), nullptr, SW_HIDE);
              if (reinterpret_cast<INT_PTR>(rc) <= 32) {
                res = clienix::JsonValue(clienix::JsonObject{{"ok", false}, {"error", "تعذرت الطباعة المباشرة لهذا النوع من الملفات. افتح الملف واطبع منه."}});
              } else {
                res = clienix::JsonValue(clienix::JsonObject{{"ok", true}});
              }
            }
          } else {
            HINSTANCE rc = nullptr;
            std::string fail_msg = "تعذر فتح الملف. تأكد من وجود برنامج يفتح هذا النوع من الملفات.";
            if (op->method == "open_document") {
              rc = ShellExecuteW(hwnd, L"open", wpath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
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
        }
        clienix::JsonValue reply = clienix::JsonValue::object();
        reply["id"] = op->id;
        reply["result"] = res;
        state->post_json_ui(reply);
      }
      return 0;
    }
    case WM_CLIENIX_SHOW_WINDOW:
      if (state) state->restore_from_tray();
      return 0;
    case WM_CLIENIX_TRAY: {
      UINT ev = LOWORD(lParam);
      if (ev == WM_LBUTTONDBLCLK || ev == WM_LBUTTONUP || ev == NIN_BALLOONUSERCLICK) {
        if (state) state->restore_from_tray();
      } else if (ev == WM_RBUTTONUP && state) {
        POINT pt{};
        GetCursorPos(&pt);
        HMENU menu = CreatePopupMenu();
        if (menu) {
          AppendMenuW(menu, MF_STRING, IDM_TRAY_OPEN, L"فتح نافذة CLIENIX");
          AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
          AppendMenuW(menu, MF_STRING, IDM_TRAY_EXIT, L"خروج نهائي من البرنامج");
          SetForegroundWindow(hwnd);
          TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd, nullptr);
          DestroyMenu(menu);
        }
      }
      return 0;
    }
    case WM_COMMAND:
      if (LOWORD(wParam) == IDM_TRAY_OPEN && state) {
        state->restore_from_tray();
        return 0;
      }
      if (LOWORD(wParam) == IDM_TRAY_EXIT && state) {
        state->force_quit.store(true);
        DestroyWindow(hwnd);
        return 0;
      }
      break;
    case WM_CLOSE:
      if (state && state->run_in_background.load() && !state->force_quit.load() && !state->shutting_down.load()) {
        ShowWindow(hwnd, SW_HIDE);
        if (!state->tray_tip_shown) {
          state->tray_tip_shown = true;
          state->show_tray_balloon("CLIENIX يعمل في الخلفية", "تم تصغير البرنامج لشريط المهام — ستصلك إشعارات التعديلات تلقائيًا.");
        }
        return 0;
      }
      DestroyWindow(hwnd);
      return 0;
    case WM_TIMER:
      if (wParam == 99) {
        KillTimer(hwnd, 99);
        if (state) state->force_quit.store(true);
        DestroyWindow(hwnd);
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
        state->remove_tray_icon();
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
  HANDLE single_inst_mutex = CreateMutexW(nullptr, FALSE, L"Local\\CLIENIX_SINGLE_INSTANCE_V1");
  if (single_inst_mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
    HWND existing = FindWindowW(L"CLIENIX_MAIN_WND", nullptr);
    if (existing) {
      PostMessageW(existing, WM_CLIENIX_SHOW_WINDOW, 0, 0);
      SetForegroundWindow(existing);
      CloseHandle(single_inst_mutex);
      return 0;
    }
  }
  HRESULT com_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
  enable_dpi_awareness_safely();
  Gdiplus::GdiplusStartupInput gdiplus_startup_input;
  ULONG_PTR gdiplus_token = 0;
  Gdiplus::GdiplusStartup(&gdiplus_token, &gdiplus_startup_input, nullptr);
  append_startup_log("CLIENIX startup begin (version=" + std::string(CLIENIX_APP_VERSION) + ", com=" + format_hr_hex(com_hr) + ")");

  HBRUSH bg_brush = nullptr;
  try {
    AppState state;
    std::string app_dir = get_exe_dir_utf8();
    fs::path app_dir_w = path_from_utf8(app_dir);
    fs::path ui_dir_w = app_dir_w / L"ui";
    std::error_code ec;
    if (!fs::exists(ui_dir_w / L"app.html", ec)) {
      append_startup_log("Missing UI bundle at: " + wide_to_utf8((ui_dir_w / L"app.html").wstring()));
      MessageBoxW(
        nullptr,
        L"ملفات واجهة البرنامج (ui\\app.html) غير موجودة أو تالفة.\nيرجى إعادة تشغيل ملف التثبيت CLIENIX Setup.exe لإصلاح التثبيت.",
        L"CLIENIX - خطأ في الملفات",
        MB_ICONERROR | MB_RTLREADING | MB_RIGHT);
      CoUninitialize();
      return 1;
    }

    std::string db_err;
    if (!state.db.init_runtime(app_dir, db_err)) {
      append_startup_log("DB init failed: " + db_err);
      MessageBoxW(
        nullptr,
        utf8_to_wide("تعذر تهيئة قاعدة البيانات:\n" + db_err + "\n\nملف السجل: " + wide_to_utf8(get_startup_log_path().wstring())).c_str(),
        L"CLIENIX - خطأ في قاعدة البيانات",
        MB_ICONERROR | MB_RTLREADING | MB_RIGHT);
    }

    LPWSTR wv2_ver = nullptr;
    HRESULT ver_hr = GetAvailableCoreWebView2BrowserVersionString(nullptr, &wv2_ver);
    if (FAILED(ver_hr) || !wv2_ver || !*wv2_ver) {
      if (wv2_ver) CoTaskMemFree(wv2_ver);
      append_startup_log("WebView2 Runtime unavailable: hr=" + format_hr_hex(ver_hr));
      int choice = MessageBoxW(
        nullptr,
        L"يحتاج برنامج CLIENIX إلى مكون Microsoft Edge WebView2 Runtime للتشغيل، وهو غير مثبت على هذا الجهاز.\n\nهل تريد فتح صفحة التنزيل الرسمية من مايكروسوفت لتثبيته الآن؟",
        L"CLIENIX - متطلب تشغيل مفقود",
        MB_YESNO | MB_ICONWARNING | MB_RTLREADING | MB_RIGHT);
      if (choice == IDYES) {
        ShellExecuteW(nullptr, L"open", L"https://go.microsoft.com/fwlink/p/?LinkId=2124703", nullptr, nullptr, SW_SHOWNORMAL);
      }
      state.db.shutdown();
      CoUninitialize();
      return 1;
    }
    append_startup_log("WebView2 runtime detected: " + wide_to_utf8(wv2_ver));
    CoTaskMemFree(wv2_ver);

    std::string theme = state.db.get_ui_prefs().get("theme").as_string("light");
    state.run_in_background.store(state.db.get_ui_prefs().get("run_in_background").as_bool(true));
    state.start_bg();

    bg_brush = CreateSolidBrush(CLIENIX_BOOT_BG);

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
    if (!hwnd) {
      DWORD win_err = GetLastError();
      append_startup_log("CreateWindowExW failed: err=" + std::to_string(win_err));
      MessageBoxW(
        nullptr,
        utf8_to_wide("تعذر إنشاء نافذة البرنامج (رمز الخطأ " + std::to_string(win_err) + ").").c_str(),
        L"CLIENIX",
        MB_ICONERROR | MB_RTLREADING | MB_RIGHT);
      state.stop_bg();
      state.db.shutdown();
      if (bg_brush) DeleteObject(bg_brush);
      if (single_inst_mutex) CloseHandle(single_inst_mutex);
      CoUninitialize();
      return 1;
    }

    state.hwnd = hwnd;
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&state));
    state.add_tray_icon(hInstance);
    SetTimer(hwnd, TIMER_STARTUP_BACKUP, 4000, nullptr);
    SetTimer(hwnd, TIMER_AUTOBACKUP, 30 * 60 * 1000, nullptr);
    SetTimer(hwnd, TIMER_UPDATE_CHECK, 2 * 60 * 60 * 1000, nullptr);

    state.sync_titlebar_theme(theme == "dark");

    ShowWindow(hwnd, nCmdShow == SW_HIDE ? SW_SHOWNORMAL : nCmdShow);
    UpdateWindow(hwnd);

    fs::path wv2_cache_base = is_dir_writable_w(app_dir_w) ? app_dir_w : get_local_clienix_dir(app_dir_w);
    fs::path user_data_path = wv2_cache_base / L"webview_cache";
    fs::create_directories(user_data_path, ec);
    std::wstring user_data_folder = user_data_path.wstring();
    append_startup_log("Using WebView2 cache folder: " + wide_to_utf8(user_data_folder));

    auto report_wv2_failure = [&state](const std::string& stage, HRESULT hr) {
      append_startup_log("WebView2 failure at " + stage + ": hr=" + format_hr_hex(hr));
      if (state.shutting_down.load()) return;
      std::string msg = "تعذر تشغيل واجهة العرض (WebView2) على هذا الجهاز.\n"
                        "المرحلة: " + stage + "\n"
                        "رمز الخطأ: " + format_hr_hex(hr) + "\n\n"
                        "يرجى تثبيت أو إصلاح Microsoft Edge WebView2 Runtime ثم إعادة المحاولة.\n"
                        "ملف التشخيص: " + wide_to_utf8(get_startup_log_path().wstring());
      MessageBoxW(state.hwnd, utf8_to_wide(msg).c_str(), L"CLIENIX - خطأ في التشغيل", MB_ICONERROR | MB_RTLREADING | MB_RIGHT);
      if (state.hwnd && IsWindow(state.hwnd)) {
        DestroyWindow(state.hwnd);
      } else {
        PostQuitMessage(1);
      }
    };

    HRESULT env_create_hr = CreateCoreWebView2EnvironmentWithOptions(
      nullptr, user_data_folder.c_str(), nullptr,
      Callback<ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler>(
        [&state, ui_dir_w, report_wv2_failure](HRESULT env_hr, ICoreWebView2Environment* env) -> HRESULT {
          if (FAILED(env_hr) || !env) {
            report_wv2_failure("CreateEnvironmentCompleted", FAILED(env_hr) ? env_hr : E_FAIL);
            return FAILED(env_hr) ? env_hr : E_FAIL;
          }
          state.webview_env = env;
          HRESULT ctrl_req_hr = env->CreateCoreWebView2Controller(
            state.hwnd,
            Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
              [&state, ui_dir_w, report_wv2_failure](HRESULT ctrl_hr, ICoreWebView2Controller* controller) -> HRESULT {
                if (FAILED(ctrl_hr) || !controller) {
                  report_wv2_failure("CreateControllerCompleted", FAILED(ctrl_hr) ? ctrl_hr : E_FAIL);
                  return FAILED(ctrl_hr) ? ctrl_hr : E_FAIL;
                }
                state.controller = controller;
                state.controller->get_CoreWebView2(&state.webview);
                if (!state.webview) {
                  report_wv2_failure("get_CoreWebView2", E_FAIL);
                  return E_FAIL;
                }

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
                  ComPtr<ICoreWebView2Settings4> settings4;
                  if (SUCCEEDED(settings.As(&settings4)) && settings4) {
                    settings4->put_IsPasswordAutosaveEnabled(FALSE);
                    settings4->put_IsGeneralAutofillEnabled(FALSE);
                  }
                }

                ComPtr<ICoreWebView2_3> webview3;
                if (SUCCEEDED(state.webview.As(&webview3))) {
                  std::wstring ui_dir = ui_dir_w.wstring();
                  webview3->SetVirtualHostNameToFolderMapping(
                    L"clienix.local", ui_dir.c_str(),
                    COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_ALLOW);
                }

                state.webview->add_NavigationCompleted(
                  Callback<ICoreWebView2NavigationCompletedEventHandler>(
                    [&state](ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs* nav_args) -> HRESULT {
                      BOOL nav_ok = TRUE;
                      COREWEBVIEW2_WEB_ERROR_STATUS status = COREWEBVIEW2_WEB_ERROR_STATUS_UNKNOWN;
                      if (nav_args) {
                        nav_args->get_IsSuccess(&nav_ok);
                        nav_args->get_WebErrorStatus(&status);
                      }
                      if (!nav_ok) {
                        append_startup_log("NavigationCompleted failed with status=" + std::to_string(static_cast<int>(status)));
                      } else {
                        append_startup_log("NavigationCompleted succeeded");
                      }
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
                      if (p.is_object() && p.contains("run_in_background")) {
                        state.run_in_background.store(p.get("run_in_background").as_bool(true));
                      }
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

                    if (method == "show_tray_balloon") {
                      state.show_tray_balloon(p.get("title").as_string("CLIENIX"), p.get("message").as_string());
                      clienix::JsonValue reply = clienix::JsonValue::object();
                      reply["id"] = id;
                      reply["result"] = clienix::JsonValue(clienix::JsonObject{{"ok", true}});
                      state.post_json_ui(reply);
                      return S_OK;
                    }

                    if (method == "exit_app") {
                      clienix::JsonValue reply = clienix::JsonValue::object();
                      reply["id"] = id;
                      reply["result"] = clienix::JsonValue(clienix::JsonObject{{"ok", true}});
                      state.post_json_ui(reply);
                      state.force_quit.store(true);
                      if (state.hwnd) DestroyWindow(state.hwnd);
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
                      std::string actor = state.get_active_user();
                      if (!state.db.can_actor_access_doc(doc_id, actor)) {
                        clienix::JsonValue reply = clienix::JsonValue::object();
                        reply["id"] = id;
                        reply["result"] = clienix::JsonValue(clienix::JsonObject{{"ok", false}, {"error", "ليست لديك صلاحية الوصول إلى هذا المستند."}});
                        state.post_json_ui(reply);
                        return S_OK;
                      }
                      std::string printer = p.get("printer").as_string();
                      std::string duplex = p.get("duplex").as_string("simplex");
                      std::string orientation = p.get("orientation").as_string("portrait");
                      std::string paper_size = p.get("paper_size").as_string("a4");
                      std::string stamp_text = build_mandatory_print_stamp_utf8(actor);
                      state.enqueue_bg([&state, id, method, doc_id, printer, duplex, orientation, paper_size, stamp_text]() {
                        std::string abs = state.db.resolve_doc_abs_path(doc_id);
                        if (state.shutting_down.load() || !state.hwnd) return;
                        auto* op = new PendingShellOp{id, method, std::move(abs), printer, duplex, orientation, paper_size, stamp_text};
                        if (!PostMessageW(state.hwnd, WM_CLIENIX_SHELL_OP, 0, reinterpret_cast<LPARAM>(op))) {
                          delete op;
                        }
                      });
                      return S_OK;
                    }

                    if (method == "open_printer_properties") {
                      std::string printer = resolve_target_printer_utf8(p.get("printer").as_string());
                      std::string duplex = p.get("duplex").as_string("simplex");
                      std::string orientation = p.get("orientation").as_string("portrait");
                      std::string paper_size = p.get("paper_size").as_string("a4");
                      clienix::JsonValue res = clienix::JsonValue::object();
                      if (printer.empty()) {
                        res["ok"] = false;
                        res["error"] = "لا توجد طابعة متاحة على الجهاز.";
                      } else {
                        std::wstring wprinter = utf8_to_wide(printer);
                        HANDLE hPrinter = nullptr;
                        if (!OpenPrinterW(const_cast<LPWSTR>(wprinter.c_str()), &hPrinter, nullptr) || !hPrinter) {
                          res["ok"] = false;
                          res["error"] = "تعذر فتح إعدادات الطابعة المحددة.";
                        } else {
                          LONG dm_bytes = DocumentPropertiesW(state.hwnd, hPrinter, const_cast<LPWSTR>(wprinter.c_str()), nullptr, nullptr, 0);
                          if (dm_bytes <= 0) {
                            ClosePrinter(hPrinter);
                            res["ok"] = false;
                            res["error"] = "تعذر قراءة خصائص الطابعة.";
                          } else {
                            std::vector<uint8_t> dm_buf(static_cast<size_t>(dm_bytes), 0);
                            bool loaded_cache = false;
                            {
                              std::lock_guard<std::mutex> lk(state.devmode_mu);
                              auto it = state.printer_devmodes.find(printer);
                              if (it != state.printer_devmodes.end() && it->second.size() == dm_buf.size()) {
                                dm_buf = it->second;
                                loaded_cache = true;
                              }
                            }
                            auto* dm = reinterpret_cast<DEVMODEW*>(dm_buf.data());
                            if (!loaded_cache) {
                              DocumentPropertiesW(state.hwnd, hPrinter, const_cast<LPWSTR>(wprinter.c_str()), dm, nullptr, DM_OUT_BUFFER);
                            }
                            apply_print_opts_to_devmode(dm, duplex, orientation, paper_size);
                            LONG dr = DocumentPropertiesW(state.hwnd, hPrinter, const_cast<LPWSTR>(wprinter.c_str()), dm, dm,
                                                          DM_IN_BUFFER | DM_IN_PROMPT | DM_OUT_BUFFER);
                            ClosePrinter(hPrinter);
                            if (dr == IDOK) {
                              {
                                std::lock_guard<std::mutex> lk(state.devmode_mu);
                                state.printer_devmodes[printer] = dm_buf;
                              }
                              std::string out_dup = "simplex";
                              if (dm->dmDuplex == DMDUP_VERTICAL) out_dup = "duplex_long";
                              else if (dm->dmDuplex == DMDUP_HORIZONTAL) out_dup = "duplex_short";
                              std::string out_ori = (dm->dmOrientation == DMORIENT_LANDSCAPE) ? "landscape" : "portrait";
                              std::string out_pap = "a4";
                              if (dm->dmPaperSize == DMPAPER_LETTER) out_pap = "letter";
                              else if (dm->dmPaperSize == DMPAPER_A5) out_pap = "a5";
                              res["ok"] = true;
                              res["accepted"] = true;
                              res["printer"] = printer;
                              res["duplex"] = out_dup;
                              res["orientation"] = out_ori;
                              res["paper_size"] = out_pap;
                            } else {
                              res["ok"] = true;
                              res["accepted"] = false;
                            }
                          }
                        }
                      }
                      clienix::JsonValue reply = clienix::JsonValue::object();
                      reply["id"] = id;
                      reply["result"] = res;
                      state.post_json_ui(reply);
                      return S_OK;
                    }

                    if (method == "print_webview_direct") {
                      std::string printer = resolve_target_printer_utf8(p.get("printer").as_string());
                      std::string duplex = p.get("duplex").as_string("simplex");
                      std::string orientation = p.get("orientation").as_string("portrait");
                      std::string paper_size = p.get("paper_size").as_string("a4");
                      std::string margin_mode = p.get("margin").as_string("normal");
                      double scale_factor = p.get("scale").as_double(1.0);
                      bool zero_margin = p.get("zero_margin").as_bool(false);
                      ComPtr<ICoreWebView2_16> wv16;
                      ComPtr<ICoreWebView2PrintSettings> psettings;
                      if (FAILED(state.webview.As(&wv16)) || !wv16 ||
                          !configure_wv2_print_settings(state, printer, duplex, orientation, paper_size, "", psettings, zero_margin, margin_mode, scale_factor)) {
                        clienix::JsonValue reply = clienix::JsonValue::object();
                        reply["id"] = id;
                        reply["result"] = clienix::JsonValue(clienix::JsonObject{{"ok", false}, {"fallback_window_print", true}});
                        state.post_json_ui(reply);
                        return S_OK;
                      }
                      HRESULT phr = wv16->Print(
                        psettings.Get(),
                        Callback<ICoreWebView2PrintCompletedHandler>(
                          [&state, id](HRESULT print_hr, COREWEBVIEW2_PRINT_STATUS status) -> HRESULT {
                            clienix::JsonValue reply = clienix::JsonValue::object();
                            reply["id"] = id;
                            if (SUCCEEDED(print_hr) && status == COREWEBVIEW2_PRINT_STATUS_SUCCEEDED) {
                              reply["result"] = clienix::JsonValue(clienix::JsonObject{{"ok", true}});
                            } else {
                              reply["result"] = clienix::JsonValue(clienix::JsonObject{
                                {"ok", false},
                                {"fallback_window_print", status != COREWEBVIEW2_PRINT_STATUS_PRINTER_UNAVAILABLE},
                                {"error", status == COREWEBVIEW2_PRINT_STATUS_PRINTER_UNAVAILABLE
                                  ? "الطابعة المحددة غير متاحة حاليًا."
                                  : "تعذرت الطباعة المباشرة على الطابعة المحددة."}
                              });
                            }
                            state.post_json_ui(reply);
                            return S_OK;
                          }).Get());
                      if (FAILED(phr)) {
                        clienix::JsonValue reply = clienix::JsonValue::object();
                        reply["id"] = id;
                        reply["result"] = clienix::JsonValue(clienix::JsonObject{{"ok", false}, {"fallback_window_print", true}});
                        state.post_json_ui(reply);
                      }
                      return S_OK;
                    }

                    if (method == "open_system_print_ui") {
                      ComPtr<ICoreWebView2_16> wv16;
                      bool shown = false;
                      if (SUCCEEDED(state.webview.As(&wv16)) && wv16) {
                        shown = SUCCEEDED(wv16->ShowPrintUI(COREWEBVIEW2_PRINT_DIALOG_KIND_SYSTEM));
                      }
                      clienix::JsonValue reply = clienix::JsonValue::object();
                      reply["id"] = id;
                      reply["result"] = clienix::JsonValue(clienix::JsonObject{{"ok", shown}, {"fallback_window_print", !shown}});
                      state.post_json_ui(reply);
                      return S_OK;
                    }

                    if (method == "export_clients_pdf") {
                      std::string suggested_name = p.get("filename").as_string("");
                      if (suggested_name.empty()) suggested_name = "CLIENIX_Clients.pdf";
                      std::wstring wsuggest = utf8_to_wide(suggested_name);
                      const bool share_to_clipboard = p.get("share_to_clipboard").as_bool(false);
                      std::string dest;
                      if (share_to_clipboard) {
                        // No save dialog: write a temporary PDF and put it on the clipboard.
                        std::wstring safe_name;
                        for (wchar_t ch : wsuggest) {
                          if (wcschr(L"\\/:*?\"<>|", ch) == nullptr && ch >= 32) safe_name.push_back(ch);
                        }
                        if (safe_name.empty()) safe_name = L"CLIENIX_Report.pdf";
                        if (safe_name.size() < 4 || _wcsicmp(safe_name.c_str() + safe_name.size() - 4, L".pdf") != 0) safe_name += L".pdf";
                        wchar_t tmp_buf[MAX_PATH]{};
                        GetTempPathW(MAX_PATH, tmp_buf);
                        std::filesystem::path share_dir = std::filesystem::path(tmp_buf) / L"CLIENIX_share";
                        std::error_code ec_dir;
                        std::filesystem::create_directories(share_dir, ec_dir);
                        dest = wide_to_utf8((share_dir / safe_name).wstring());
                      } else {
                        dest = win32_pick_save_file(state.hwnd, L"PDF Document (*.pdf)\0*.pdf\0", wsuggest.c_str(), L"pdf");
                      }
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
                      // Same paper size / orientation / margins / scale as chosen in the print panel.
                      ComPtr<ICoreWebView2PrintSettings> pdf_settings;
                      if (p.contains("paper_size") || p.contains("orientation") || p.contains("margin") || p.contains("scale")) {
                        if (!configure_wv2_print_settings(state, "", "simplex", p.get("orientation").as_string("portrait"),
                                                          p.get("paper_size").as_string("a4"), "", pdf_settings,
                                                          p.get("zero_margin").as_bool(false),
                                                          p.get("margin").as_string("normal"),
                                                          p.get("scale").as_double(1.0))) {
                          pdf_settings.Reset();
                        }
                      }
                      HRESULT phr = wv7->PrintToPdf(
                        wdest.c_str(), pdf_settings.Get(),
                        Callback<ICoreWebView2PrintToPdfCompletedHandler>(
                          [&state, id, share_to_clipboard, wdest](HRESULT hr, BOOL isOk) -> HRESULT {
                            clienix::JsonValue reply = clienix::JsonValue::object();
                            reply["id"] = id;
                            bool good = SUCCEEDED(hr) && isOk == TRUE;
                            std::string err_text = good ? "" : "تعذر إنشاء ملف PDF.";
                            if (good && share_to_clipboard && !copy_files_to_clipboard(state.hwnd, {wdest})) {
                              good = false;
                              err_text = "تعذر نسخ الملف للحافظة.";
                            }
                            reply["result"] = clienix::JsonValue(clienix::JsonObject{
                              {"ok", good},
                              {"error", err_text}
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

                HRESULT nav_hr = state.webview->Navigate(L"https://clienix.local/app.html");
                if (FAILED(nav_hr)) {
                  report_wv2_failure("Navigate", nav_hr);
                }
                return S_OK;
              }).Get());
          if (FAILED(ctrl_req_hr)) {
            report_wv2_failure("CreateCoreWebView2Controller", ctrl_req_hr);
          }
          return ctrl_req_hr;
        }).Get());

    if (FAILED(env_create_hr)) {
      report_wv2_failure("CreateCoreWebView2EnvironmentWithOptions", env_create_hr);
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0)) {
      TranslateMessage(&msg);
      DispatchMessageW(&msg);
    }

    state.remove_tray_icon();
    state.stop_bg();
    state.db.shutdown();
    if (bg_brush) DeleteObject(bg_brush);
    if (single_inst_mutex) CloseHandle(single_inst_mutex);
    if (gdiplus_token) Gdiplus::GdiplusShutdown(gdiplus_token);
    CoUninitialize();
    return static_cast<int>(msg.wParam);
  } catch (const std::exception& ex) {
    append_startup_log(std::string("Unhandled C++ exception in wWinMain: ") + ex.what());
    MessageBoxW(
      nullptr,
      utf8_to_wide(std::string("حدث خطأ غير متوقع أثناء تشغيل البرنامج:\n") + ex.what() +
                   "\n\nملف السجل: " + wide_to_utf8(get_startup_log_path().wstring())).c_str(),
      L"CLIENIX - خطأ",
      MB_ICONERROR | MB_RTLREADING | MB_RIGHT);
  } catch (...) {
    append_startup_log("Unhandled unknown exception in wWinMain");
    MessageBoxW(
      nullptr,
      utf8_to_wide("حدث خطأ غير معروف أثناء تشغيل البرنامج.\n\nملف السجل: " +
                   wide_to_utf8(get_startup_log_path().wstring())).c_str(),
      L"CLIENIX - خطأ",
      MB_ICONERROR | MB_RTLREADING | MB_RIGHT);
  }
  if (bg_brush) DeleteObject(bg_brush);
  if (single_inst_mutex) CloseHandle(single_inst_mutex);
  if (gdiplus_token) Gdiplus::GdiplusShutdown(gdiplus_token);
  CoUninitialize();
  return 1;
}
