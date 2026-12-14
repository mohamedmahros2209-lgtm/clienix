#define CLIENIX_REPO_HEX "3b3b3d6f76657c702d4c230f012d393f04"

#include "json.hpp"
#include "crypto.hpp"
#include "license.hpp"
#include "updater.hpp"
#include "sql_compat.hpp"
#include "xlsx_compat.hpp"

#include <cassert>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

using namespace clienix;

void test_json() {
  std::string raw = R"({"ok":true,"count":42,"title":"مكتب المحاسبة","items":[1,2,"شركة النور"]})";
  bool ok = false;
  JsonValue v = JsonValue::parse(raw, &ok);
  assert(ok);
  assert(v.get("ok").as_bool() == true);
  assert(v.get("count").as_int() == 42);
  assert(v.get("title").as_string() == "مكتب المحاسبة");
  assert(v.get("items").as_array().size() == 3);
  assert(v.get("items").as_array()[2].as_string() == "شركة النور");
  std::string dumped = v.dump();
  bool ok2 = false;
  JsonValue v2 = JsonValue::parse(dumped, &ok2);
  assert(ok2 && v2.get("count").as_int() == 42);
}

void test_crypto_nist_and_pbkdf2() {
  assert(crypto::sha256_hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  assert(crypto::sha256_hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");

  std::string h = crypto::hash_password("Secret@123");
  assert(h.rfind("pbkdf2_sha256$100000$", 0) == 0);
  bool upgrade = false;
  assert(crypto::verify_password_hash("Secret@123", h, upgrade) == true);
  assert(upgrade == false);
  assert(crypto::verify_password_hash("WrongPass", h, upgrade) == false);

  // Legacy SHA-256 hash should verify & trigger upgrade=true
  std::string legacy = crypto::sha256_hex("admin");
  assert(crypto::verify_password_hash("admin", legacy, upgrade) == true);
  assert(upgrade == true);

  // XOR obfuscation roundtrip
  std::string slug = "myorg/clienix-app";
  std::string hex = crypto::xor_encode_hex(slug, 0x5A);
  assert(hex.find("myorg") == std::string::npos);
  assert(hex.find("github") == std::string::npos);
  assert(crypto::xor_decode_hex(hex, 0x5A) == slug);
}

void test_dormant_licensing() {
  // Default build mode MUST keep licensing disabled (100% free)
  assert(licensing::is_licensing_enabled() == false);
  auto free_status = licensing::evaluate_license("/nonexistent_license_file.dat");
  assert(free_status.enabled == false);
  assert(free_status.valid == true);
  assert(free_status.free_mode == true);

  // When forced ON (simulating future paid release), valid signed key succeeds & missing/expired/foreign fails
  auto locked_status = licensing::evaluate_license("/nonexistent_license_file.dat", true);
  assert(locked_status.enabled == true);
  assert(locked_status.valid == false);
  assert(locked_status.free_mode == false);

  std::string hwid = crypto::get_machine_hwid();
  std::string valid_key = licensing::generate_signed_key("PRO", "20991231", hwid);
  std::string tier, exp, err;
  assert(licensing::verify_license_key(valid_key, hwid, tier, exp, err, "20261206") == true);
  assert(tier == "PRO");
  assert(exp == "2099-12-31");

  // Tampered signature rejected
  std::string bad_key = valid_key;
  bad_key.back() = (bad_key.back() == 'A') ? 'B' : 'A';
  assert(licensing::verify_license_key(bad_key, hwid, tier, exp, err, "20261206") == false);

  // Expired key rejected
  std::string old_key = licensing::generate_signed_key("PRO", "20250101", hwid);
  assert(licensing::verify_license_key(old_key, hwid, tier, exp, err, "20261206") == false);
}

void test_hidden_updater_and_safe_ui_json() {
  assert(updater::SemVer::parse("v1.0.3") > updater::SemVer::parse("1.0.2"));
  assert(updater::SemVer::parse("v1.0.2") > updater::SemVer::parse("1.0.1"));
  assert(!(updater::SemVer::parse("1.0.1") > updater::SemVer::parse("v1.0.1")));

  std::string gh_json = R"({
    "tag_name": "v1.0.2",
    "body": "تحسينات عامة وسرعة البحث",
    "assets": [
      {
        "name": "CLIENIX Setup.exe",
        "size": 14500123,
        "browser_download_url": "https://github.com/secret-owner/secret-repo/releases/download/v1.0.2/CLIENIX.Setup.exe"
      }
    ]
  })";
  auto rel = updater::parse_github_release_json(gh_json, "1.0.1");
  assert(rel.ok == true);
  assert(rel.update_available == true);
  assert(rel.latest_version == "1.0.2");
  assert(rel.internal_installer_url.find("github.com") != std::string::npos);

  // Crucial security/privacy invariant: UI JSON never exposes URL, repo, or download source
  JsonValue ui_json = updater::release_info_to_safe_ui_json(rel);
  std::string serialized = ui_json.dump();
  assert(serialized.find("github") == std::string::npos);
  assert(serialized.find("https://") == std::string::npos);
  assert(serialized.find("secret-owner") == std::string::npos);
  assert(serialized.find("browser_download_url") == std::string::npos);
  assert(ui_json.get("update_available").as_bool() == true);
  assert(ui_json.get("latest_version").as_string() == "1.0.2");
}

void test_sql_compat_and_tax_validation() {
  std::string tax_out, err;
  assert(sql_compat::validate_tax_number("١٢٣٤٥٦٧٨٩", tax_out, err) == true);
  assert(tax_out == "123456789");
  assert(sql_compat::validate_tax_number("300-400-500", tax_out, err) == true);
  assert(tax_out == "300400500");
  assert(sql_compat::validate_tax_number("12345", tax_out, err) == false);

  assert(sql_compat::normalize_legal_entity("1") == "فردي");
  assert(sql_compat::normalize_legal_entity("٦") == "ذات مسؤولية محدودة");
  assert(sql_compat::normalize_legal_entity("9 - مساهمة") == "مساهمة");
  assert(sql_compat::legal_entity_code("ذات مسؤولية محدودة") == "6");
  assert(sql_compat::legal_entity_code("4") == "4");

  std::string q1 = "INSERT OR IGNORE INTO users (id, username) VALUES (?, '?literal?')";
  std::string pg1 = sql_compat::translate_sql_to_postgres(q1);
  assert(pg1.find("INSERT INTO users") != std::string::npos);
  assert(pg1.find("$1") != std::string::npos);
  assert(pg1.find("'?literal?'") != std::string::npos);
  assert(pg1.find("ON CONFLICT DO NOTHING") != std::string::npos);

  auto stmts = sql_compat::sqlite_schema_statements();
  assert(stmts.size() >= 19);
  bool found_doc_date = false;
  bool found_national_id = false;
  bool found_user_view_perms = false;
  bool found_client_reports = false;
  bool found_reports_idx = false;
  bool found_user_client_files = false;
  for (const auto& s : stmts) {
    assert(s.find("idx_documents_deleted") == std::string::npos);
    assert(s.find("UNIQUE(file_number, file_sub)") == std::string::npos);
    if (s.find("CREATE TABLE IF NOT EXISTS users") != std::string::npos &&
        s.find("can_view_phone INTEGER NOT NULL DEFAULT 1") != std::string::npos &&
        s.find("can_view_tax_office INTEGER NOT NULL DEFAULT 1") != std::string::npos &&
        s.find("can_view_reports INTEGER NOT NULL DEFAULT 1") != std::string::npos) {
      found_user_view_perms = true;
    }
    if (s.find("CREATE TABLE IF NOT EXISTS clients") != std::string::npos &&
        s.find("national_id TEXT NOT NULL DEFAULT ''") != std::string::npos &&
        s.find("tax_office TEXT NOT NULL DEFAULT ''") != std::string::npos &&
        s.find("legal_entity TEXT NOT NULL DEFAULT ''") != std::string::npos &&
        s.find("commercial_register TEXT NOT NULL DEFAULT ''") != std::string::npos) {
      found_national_id = true;
    }
    if (s.find("CREATE TABLE IF NOT EXISTS documents") != std::string::npos &&
        s.find("doc_date TEXT") != std::string::npos) {
      found_doc_date = true;
    }
    if (s.find("CREATE TABLE IF NOT EXISTS client_reports") != std::string::npos &&
        s.find("category TEXT NOT NULL") != std::string::npos &&
        s.find("created_by TEXT NOT NULL") != std::string::npos) {
      found_client_reports = true;
    }
    if (s.find("idx_client_reports_cid") != std::string::npos) {
      found_reports_idx = true;
    }
    if (s.find("CREATE TABLE IF NOT EXISTS user_client_files") != std::string::npos &&
        s.find("file_id INTEGER NOT NULL") != std::string::npos) {
      found_user_client_files = true;
    }
  }
  assert(found_doc_date);
  assert(found_national_id);
  assert(found_user_view_perms);
  assert(found_client_reports);
  assert(found_reports_idx);
  assert(found_user_client_files);
  auto post_idx = sql_compat::post_migration_index_statements();
  assert(!post_idx.empty());
  assert(post_idx[0].find("idx_documents_deleted") != std::string::npos);
}

void test_xlsx_compat() {
  // 1. Template .xlsx roundtrip via parse_xlsx_bytes (11 client cols + 12 portal cols = 23 cols)
  auto tpl = xlsx_compat::generate_clients_template_xlsx_bytes();
  assert(tpl.size() > 200);
  assert(tpl[0] == 'P' && tpl[1] == 'K');
  std::vector<std::vector<std::string>> parsed;
  std::string err;
  assert(xlsx_compat::parse_xlsx_bytes(tpl, parsed, err));
  assert(parsed.size() == 1);
  assert(parsed[0].size() == 23);
  assert(parsed[0][0] == "اسم العميل");
  assert(parsed[0][1] == "رقم الفصل (الملف)");
  assert(parsed[0][2] == "الرقم الفرعي");
  assert(parsed[0][3] == "رقم التسجيل");
  assert(parsed[0][4] == "رقم السجل");
  assert(parsed[0][5] == "الرقم القومي");
  assert(parsed[0][6] == "العنوان");
  assert(parsed[0][7] == "المأمورية التابع لها");
  assert(parsed[0][8] == "الكيان القانوني (1-9)");
  assert(parsed[0][9] == "النشاط");
  assert(parsed[0][10] == "رقم التليفون");
  assert(parsed[0][11] == "اسم مستخدم الضرائب العامة");
  assert(parsed[0][12] == "كلمة سر الضرائب العامة");
  assert(parsed[0][13] == "بريد الضرائب العامة");
  assert(parsed[0][14] == "كلمة سر بريد الضرائب العامة");
  assert(parsed[0][15] == "اسم مستخدم الساب");
  assert(parsed[0][16] == "كلمة سر الساب");
  assert(parsed[0][17] == "بريد الساب");
  assert(parsed[0][18] == "كلمة سر بريد الساب");
  assert(parsed[0][19] == "اسم مستخدم الفاتورة الإلكترونية");
  assert(parsed[0][20] == "كلمة سر الفاتورة الإلكترونية");
  assert(parsed[0][21] == "بريد الفاتورة الإلكترونية");
  assert(parsed[0][22] == "كلمة سر بريد الفاتورة الإلكترونية");

  auto col_map = xlsx_compat::detect_client_sheet_columns(parsed[0]);
  assert(col_map.has_header == true);
  assert(col_map.name == 0);
  assert(col_map.file == 1);
  assert(col_map.file_sub == 2);
  assert(col_map.tax == 3);
  assert(col_map.comm == 4);
  assert(col_map.national_id == 5);
  assert(col_map.address == 6);
  assert(col_map.tax_office == 7);
  assert(col_map.legal_entity == 8);
  assert(col_map.activity == 9);
  assert(col_map.phone == 10);
  assert(col_map.tax_portal.user == 11);
  assert(col_map.tax_portal.password == 12);
  assert(col_map.tax_portal.email == 13);
  assert(col_map.tax_portal.email_password == 14);
  assert(col_map.sab_portal.user == 15);
  assert(col_map.sab_portal.password == 16);
  assert(col_map.sab_portal.email == 17);
  assert(col_map.sab_portal.email_password == 18);
  assert(col_map.einvoice_portal.user == 19);
  assert(col_map.einvoice_portal.password == 20);
  assert(col_map.einvoice_portal.email == 21);
  assert(col_map.einvoice_portal.email_password == 22);

  // 2. Full client + portals export .xlsx roundtrip + XML escaping
  assert(xlsx_compat::xml_escape("A & B <C> \"D\" 'E'") == "A &amp; B &lt;C&gt; &quot;D&quot; &apos;E&apos;");
  xlsx_compat::ImportedClientRow row1;
  row1.client_name = "شركة الأمل & النجاح";
  row1.file_number = "204";
  row1.file_sub = "1";
  row1.tax_number = "987654321";
  row1.commercial_register = "";
  row1.national_id = "29501010123456";
  row1.address = "الجيزة";
  row1.tax_office = "مأمورية ضرائب الجيزة أول";
  row1.legal_entity = "6";
  row1.activity = "مقاولات";
  row1.phone = "01234567890";
  row1.contact_person = "أحمد علي";
  row1.notes = "ملحوظة <هامة>";
  row1.tax_portal = {"tax_u1", "TaxP@ss1", "tax1@gmail.com", "MailP@ss1"};
  row1.sab_portal = {"sab_u1", "SabP@ss1", "sab1@gmail.com", "SabMail1"};
  row1.einvoice_portal = {"einv_u1", "EinvP@ss1", "einv1@gmail.com", "EinvMail1"};
  auto exp_xlsx = xlsx_compat::generate_clients_xlsx_bytes({row1});
  assert(exp_xlsx.size() > 300);
  auto check_ooxml_legal_comment = [](const std::vector<uint8_t>& zip_bytes) {
    std::string raw(reinterpret_cast<const char*>(zip_bytes.data()), zip_bytes.size());
    assert(raw.find("xl/comments1.xml") != std::string::npos);
    assert(raw.find("xl/drawings/vmlDrawing1.vml") != std::string::npos);
    assert(raw.find("xl/worksheets/_rels/sheet1.xml.rels") != std::string::npos);
    assert(raw.find("ref=\"I1\"") != std::string::npos);
    assert(raw.find("1 = فردي") != std::string::npos);
    assert(raw.find("9 = مساهمة") != std::string::npos);
  };
  check_ooxml_legal_comment(tpl);
  check_ooxml_legal_comment(exp_xlsx);
  std::vector<std::vector<std::string>> exp_parsed;
  assert(xlsx_compat::parse_xlsx_bytes(exp_xlsx, exp_parsed, err));
  assert(exp_parsed.size() == 2);
  assert(exp_parsed[0].size() == 25);
  assert(exp_parsed[0][0] == "اسم العميل");
  assert(exp_parsed[0][1] == "رقم الفصل (الملف)");
  assert(exp_parsed[0][2] == "الرقم الفرعي");
  assert(exp_parsed[0][5] == "الرقم القومي");
  assert(exp_parsed[0][7] == "المأمورية التابع لها");
  assert(exp_parsed[0][8] == "الكيان القانوني");
  assert(exp_parsed[1][0] == "شركة الأمل & النجاح");
  assert(exp_parsed[1][1] == "204");
  assert(exp_parsed[1][2] == "1");
  assert(exp_parsed[1][3] == "987654321");
  assert(exp_parsed[1][4] == "");
  assert(exp_parsed[1][5] == "29501010123456");
  assert(exp_parsed[1][7] == "مأمورية ضرائب الجيزة أول");
  assert(exp_parsed[1][8] == "6");
  assert(exp_parsed[1][12] == "ملحوظة <هامة>");

  auto exp_map = xlsx_compat::detect_client_sheet_columns(exp_parsed[0]);
  auto exp_roundtrip = xlsx_compat::map_client_row(exp_parsed[1], exp_map);
  assert(exp_roundtrip.national_id == "29501010123456");
  assert(exp_roundtrip.tax_office == "مأمورية ضرائب الجيزة أول");
  assert(sql_compat::normalize_legal_entity(exp_roundtrip.legal_entity) == "ذات مسؤولية محدودة");
  assert(exp_roundtrip.commercial_register.empty());
  assert(exp_roundtrip.tax_portal.portal_user == "tax_u1");
  assert(exp_roundtrip.tax_portal.portal_password == "TaxP@ss1");
  assert(exp_roundtrip.tax_portal.gmail_email == "tax1@gmail.com");
  assert(exp_roundtrip.tax_portal.gmail_password == "MailP@ss1");
  assert(exp_roundtrip.sab_portal.portal_user == "sab_u1");
  assert(exp_roundtrip.sab_portal.gmail_password == "SabMail1");
  assert(exp_roundtrip.einvoice_portal.portal_user == "einv_u1");
  assert(exp_roundtrip.einvoice_portal.gmail_email == "einv1@gmail.com");
  assert(exp_roundtrip.einvoice_portal.gmail_password == "EinvMail1");

  // 3. CSV semicolon Arabic row + numeric legal_entity + shorthand file/sub + optional commercial_register
  std::string csv =
    "اسم العميل;رقم الملف;رقم التسجيل;رقم السجل;الرقم القومي;العنوان;المأمورية التابع لها;الكيان القانوني;النشاط;رقم التليفون\r\n"
    "شركة النور للتجارة;105/2;١٢٣٤٥٦٧٨٩;;٢٩٠٠١٠٢٠٣٠٤٠٥٠;القاهرة - مدينة نصر;مأمورية ضرائب مدينة نصر;٦;استيراد وتصدير;01012345678\r\n";
  auto csv_rows = xlsx_compat::parse_csv_rows(csv);
  assert(csv_rows.size() == 2);
  auto cm2 = xlsx_compat::detect_client_sheet_columns(csv_rows[0]);
  auto mapped = xlsx_compat::map_client_row(csv_rows[1], cm2);
  assert(mapped.client_name == "شركة النور للتجارة");
  assert(mapped.file_number == "105");
  assert(mapped.file_sub == "2");
  assert(mapped.tax_number == "١٢٣٤٥٦٧٨٩");
  std::string norm_tax, tax_err;
  assert(sql_compat::validate_tax_number(mapped.tax_number, norm_tax, tax_err));
  assert(norm_tax == "123456789");
  assert(mapped.commercial_register.empty());
  assert(mapped.national_id == "٢٩٠٠١٠٢٠٣٠٤٠٥٠");
  assert(sql_compat::normalize_digits(mapped.national_id) == "29001020304050");
  assert(mapped.address == "القاهرة - مدينة نصر");
  assert(mapped.tax_office == "مأمورية ضرائب مدينة نصر");
  assert(sql_compat::normalize_legal_entity(mapped.legal_entity) == "ذات مسؤولية محدودة");
  assert(mapped.activity == "استيراد وتصدير");
  assert(mapped.phone == "01012345678");

  // 4. DOCX text extraction preview
  auto docx_zip = xlsx_compat::build_store_zip({
    {"word/document.xml", "<w:document><w:body><w:p><w:r><w:t>إقرار ضريبي</w:t></w:r></w:p><w:p><w:r><w:t>بند 1</w:t></w:r></w:p></w:body></w:document>"}
  });
  std::string docx_txt;
  assert(xlsx_compat::parse_docx_preview_text(docx_zip, docx_txt, err));
  assert(docx_txt == "إقرار ضريبي\nبند 1");
}

void test_streaming_backup_zip() {
  namespace fs = std::filesystem;
  std::string clean;
  assert(xlsx_compat::sanitize_zip_rel_path("../secret.txt", clean) == false);
  assert(xlsx_compat::sanitize_zip_rel_path("Archive/../../etc/passwd", clean) == false);
  assert(xlsx_compat::sanitize_zip_rel_path("C:\\Users\\test.pdf", clean) == false);
  assert(xlsx_compat::sanitize_zip_rel_path("Archive\\101 - شركة النور\\إقرار.pdf", clean) == true);
  assert(clean == "Archive/101 - شركة النور/إقرار.pdf");

  fs::path tmp_dir = fs::temp_directory_path() / "clienix_zip_backup_test";
  std::error_code ec;
  fs::remove_all(tmp_dir, ec);
  fs::create_directories(tmp_dir, ec);

  fs::path scan_src = tmp_dir / "scan_sample.pdf";
  std::string binary_payload("%PDF-1.7\x00\x01\xFE\xFF" "CLIENIX_SCAN_BINARY_DATA", 36);
  for (int i = 0; i < 2000; ++i) binary_payload += "ABCD0123456789";
  {
    std::ofstream fout(scan_src, std::ios::binary | std::ios::trunc);
    fout.write(binary_payload.data(), static_cast<std::streamsize>(binary_payload.size()));
  }

  fs::path zip_path = tmp_dir / "full_backup.zip";
  std::vector<xlsx_compat::ZipStreamSource> sources = {
    {"manifest.json", false, {}, R"({"format":"clienix_full_backup_v2","files_bundled":1})"},
    {"database.json", false, {}, R"({"tables":{"clients":[{"id":1,"client_name":"شركة النور"}]}})"},
    {"Archive/101 - شركة النور/2026/scan_sample.pdf", true, scan_src, ""}
  };

  std::string err;
  assert(xlsx_compat::write_store_zip_to_file(zip_path, sources, err));
  assert(fs::exists(zip_path, ec));

  std::vector<xlsx_compat::ZipEntryInfo> entries;
  assert(xlsx_compat::list_zip_file_entries(zip_path, entries, err));
  assert(entries.size() == 3);

  bool found_db = false;
  bool found_scan = false;
  for (const auto& e : entries) {
    if (e.name == "database.json") {
      std::string db_str;
      assert(xlsx_compat::extract_zip_entry_to_memory(zip_path, e, db_str, err));
      assert(db_str.find("شركة النور") != std::string::npos);
      found_db = true;
    } else if (e.name == "Archive/101 - شركة النور/2026/scan_sample.pdf") {
      fs::path restored_scan = tmp_dir / "restored_scan.pdf";
      assert(xlsx_compat::extract_zip_entry_to_file(zip_path, e, restored_scan, err));
      std::ifstream fin(restored_scan, std::ios::binary);
      std::string restored_bytes((std::istreambuf_iterator<char>(fin)), std::istreambuf_iterator<char>());
      assert(restored_bytes == binary_payload);
      found_scan = true;
    }
  }
  assert(found_db && found_scan);
  fs::remove_all(tmp_dir, ec);
}

int main() {
  test_json();
  test_crypto_nist_and_pbkdf2();
  test_dormant_licensing();
  test_hidden_updater_and_safe_ui_json();
  test_sql_compat_and_tax_validation();
  test_xlsx_compat();
  test_streaming_backup_zip();
  std::cout << "All CLIENIX C++20 core unit tests passed successfully.\n";
  return 0;
}
