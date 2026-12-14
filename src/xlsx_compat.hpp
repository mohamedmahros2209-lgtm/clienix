#pragma once

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace clienix::xlsx_compat {

inline std::string trim_copy(const std::string& s) {
  size_t a = 0;
  while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
  size_t b = s.size();
  while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
  return s.substr(a, b - a);
}

inline std::string lower_ascii(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

inline uint32_t crc32_update(uint32_t running_crc, const uint8_t* data, size_t len) {
  uint32_t crc = running_crc;
  for (size_t i = 0; i < len; ++i) {
    crc ^= data[i];
    for (int b = 0; b < 8; ++b) {
      crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
    }
  }
  return crc;
}

inline uint32_t crc32_bytes(const uint8_t* data, size_t len) {
  return ~crc32_update(0xFFFFFFFFu, data, len);
}

inline uint16_t read_u16_le(const uint8_t* p) {
  return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

inline uint32_t read_u32_le(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) |
         (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

inline void write_u16_le(std::vector<uint8_t>& out, uint16_t v) {
  out.push_back(static_cast<uint8_t>(v & 0xFFu));
  out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
}

inline void write_u32_le(std::vector<uint8_t>& out, uint32_t v) {
  out.push_back(static_cast<uint8_t>(v & 0xFFu));
  out.push_back(static_cast<uint8_t>((v >> 8) & 0xFFu));
  out.push_back(static_cast<uint8_t>((v >> 16) & 0xFFu));
  out.push_back(static_cast<uint8_t>((v >> 24) & 0xFFu));
}

namespace detail {

struct BitReader {
  const uint8_t* data = nullptr;
  size_t len = 0;
  size_t byte_pos = 0;
  uint32_t bit_buf = 0;
  int bit_cnt = 0;

  bool ensure(int n) {
    while (bit_cnt < n) {
      if (byte_pos >= len) return false;
      bit_buf |= static_cast<uint32_t>(data[byte_pos++]) << bit_cnt;
      bit_cnt += 8;
    }
    return true;
  }

  int read_bits(int n, bool* ok = nullptr) {
    if (n == 0) {
      if (ok) *ok = true;
      return 0;
    }
    if (!ensure(n)) {
      if (ok) *ok = false;
      return 0;
    }
    int v = static_cast<int>(bit_buf & ((1u << n) - 1u));
    bit_buf >>= n;
    bit_cnt -= n;
    if (ok) *ok = true;
    return v;
  }

  void align_byte() {
    int skip = bit_cnt & 7;
    bit_buf >>= skip;
    bit_cnt -= skip;
  }
};

struct HuffTree {
  static constexpr int MAX_BITS = 15;
  std::array<int, MAX_BITS + 1> count{};
  std::vector<int> symbols;

  bool build(const int* lengths, int num_syms) {
    count.fill(0);
    for (int i = 0; i < num_syms; ++i) {
      if (lengths[i] < 0 || lengths[i] > MAX_BITS) return false;
      count[lengths[i]]++;
    }
    if (count[0] == num_syms) {
      symbols.clear();
      return true;
    }
    int left = 1;
    for (int len = 1; len <= MAX_BITS; ++len) {
      left <<= 1;
      left -= count[len];
      if (left < 0) return false;
    }
    std::array<int, MAX_BITS + 1> offs{};
    for (int len = 1; len < MAX_BITS; ++len) {
      offs[len + 1] = offs[len] + count[len];
    }
    symbols.assign(static_cast<size_t>(num_syms), 0);
    for (int sym = 0; sym < num_syms; ++sym) {
      if (lengths[sym] != 0) {
        symbols[static_cast<size_t>(offs[lengths[sym]]++)] = sym;
      }
    }
    return true;
  }

  int decode(BitReader& br, bool* ok) const {
    int code = 0;
    int first = 0;
    int index = 0;
    for (int len = 1; len <= MAX_BITS; ++len) {
      bool bit_ok = false;
      code |= br.read_bits(1, &bit_ok);
      if (!bit_ok) {
        if (ok) *ok = false;
        return -1;
      }
      int cnt = count[len];
      if (code - cnt < first) {
        int idx = index + (code - first);
        if (idx < 0 || static_cast<size_t>(idx) >= symbols.size()) {
          if (ok) *ok = false;
          return -1;
        }
        if (ok) *ok = true;
        return symbols[static_cast<size_t>(idx)];
      }
      index += cnt;
      first += cnt;
      first <<= 1;
      code <<= 1;
    }
    if (ok) *ok = false;
    return -1;
  }
};

inline bool inflate_codes(BitReader& br, const HuffTree& lit_tree, const HuffTree& dist_tree,
                          std::vector<uint8_t>& out, size_t max_out) {
  static constexpr int lens[29] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
  };
  static constexpr int lext[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
    3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
  };
  static constexpr int dists[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
  };
  static constexpr int dext[30] = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
    7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
  };

  while (true) {
    bool ok = false;
    int sym = lit_tree.decode(br, &ok);
    if (!ok) return false;
    if (sym < 256) {
      if (out.size() >= max_out) return false;
      out.push_back(static_cast<uint8_t>(sym));
    } else if (sym == 256) {
      return true;
    } else {
      sym -= 257;
      if (sym < 0 || sym >= 29) return false;
      int len = lens[sym] + br.read_bits(lext[sym], &ok);
      if (!ok) return false;
      int dsym = dist_tree.decode(br, &ok);
      if (!ok || dsym < 0 || dsym >= 30) return false;
      int dist = dists[dsym] + br.read_bits(dext[dsym], &ok);
      if (!ok || dist <= 0 || static_cast<size_t>(dist) > out.size()) return false;
      if (out.size() + static_cast<size_t>(len) > max_out) return false;
      for (int i = 0; i < len; ++i) {
        out.push_back(out[out.size() - static_cast<size_t>(dist)]);
      }
    }
  }
}

inline bool inflate_raw(const uint8_t* src, size_t src_len, std::vector<uint8_t>& out, size_t max_out = 64u * 1024u * 1024u) {
  out.clear();
  BitReader br{src, src_len, 0, 0, 0};
  bool bfinal = false;
  while (!bfinal) {
    bool ok = false;
    bfinal = (br.read_bits(1, &ok) != 0);
    if (!ok) return false;
    int btype = br.read_bits(2, &ok);
    if (!ok) return false;
    if (btype == 0) {
      br.align_byte();
      uint16_t len = static_cast<uint16_t>(br.read_bits(16, &ok));
      if (!ok) return false;
      uint16_t nlen = static_cast<uint16_t>(br.read_bits(16, &ok));
      if (!ok || static_cast<uint16_t>(len ^ 0xFFFFu) != nlen) return false;
      if (out.size() + len > max_out) return false;
      for (uint16_t i = 0; i < len; ++i) {
        int b = br.read_bits(8, &ok);
        if (!ok) return false;
        out.push_back(static_cast<uint8_t>(b));
      }
    } else if (btype == 1) {
      std::array<int, 288> ll{};
      int i = 0;
      for (; i < 144; ++i) ll[i] = 8;
      for (; i < 256; ++i) ll[i] = 9;
      for (; i < 280; ++i) ll[i] = 7;
      for (; i < 288; ++i) ll[i] = 8;
      std::array<int, 30> dl{};
      dl.fill(5);
      HuffTree lt, dt;
      if (!lt.build(ll.data(), 288) || !dt.build(dl.data(), 30)) return false;
      if (!inflate_codes(br, lt, dt, out, max_out)) return false;
    } else if (btype == 2) {
      static constexpr int order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
      int hlit = br.read_bits(5, &ok) + 257;
      if (!ok) return false;
      int hdist = br.read_bits(5, &ok) + 1;
      if (!ok) return false;
      int hclen = br.read_bits(4, &ok) + 4;
      if (!ok || hlit > 286 || hdist > 30) return false;

      std::array<int, 19> cl_lens{};
      for (int i = 0; i < hclen; ++i) {
        cl_lens[order[i]] = br.read_bits(3, &ok);
        if (!ok) return false;
      }
      HuffTree cl_tree;
      if (!cl_tree.build(cl_lens.data(), 19)) return false;

      std::vector<int> all_lens(static_cast<size_t>(hlit + hdist), 0);
      int idx = 0;
      while (idx < hlit + hdist) {
        int sym = cl_tree.decode(br, &ok);
        if (!ok) return false;
        if (sym < 16) {
          all_lens[static_cast<size_t>(idx++)] = sym;
        } else {
          int val = 0;
          int rep = 0;
          if (sym == 16) {
            if (idx == 0) return false;
            val = all_lens[static_cast<size_t>(idx - 1)];
            rep = 3 + br.read_bits(2, &ok);
          } else if (sym == 17) {
            rep = 3 + br.read_bits(3, &ok);
          } else {
            rep = 11 + br.read_bits(7, &ok);
          }
          if (!ok || idx + rep > hlit + hdist) return false;
          for (int k = 0; k < rep; ++k) all_lens[static_cast<size_t>(idx++)] = val;
        }
      }
      HuffTree lt, dt;
      if (!lt.build(all_lens.data(), hlit) || !dt.build(all_lens.data() + hlit, hdist)) return false;
      if (!inflate_codes(br, lt, dt, out, max_out)) return false;
    } else {
      return false;
    }
  }
  return true;
}

} // namespace detail

struct ZipEntry {
  std::string name;
  uint16_t method = 0;
  uint32_t comp_size = 0;
  uint32_t uncomp_size = 0;
  uint32_t local_offset = 0;
};

inline bool read_zip_entries(const std::vector<uint8_t>& zip_bytes,
                             std::unordered_map<std::string, std::string>& files_out,
                             std::string& err_out) {
  files_out.clear();
  if (zip_bytes.size() < 22) {
    err_out = "ملف Excel غير مكتمل أو تالف.";
    return false;
  }

  size_t min_search = (zip_bytes.size() > 65557) ? (zip_bytes.size() - 65557) : 0;
  size_t eocd = std::string::npos;
  for (size_t i = zip_bytes.size() - 22; ; --i) {
    if (zip_bytes[i] == 0x50 && zip_bytes[i + 1] == 0x4B &&
        zip_bytes[i + 2] == 0x05 && zip_bytes[i + 3] == 0x06) {
      eocd = i;
      break;
    }
    if (i == min_search) break;
  }
  if (eocd == std::string::npos) {
    err_out = "الملف المختار ليس بصيغة XLSX صالحة.";
    return false;
  }

  uint16_t total_entries = read_u16_le(&zip_bytes[eocd + 10]);
  uint32_t cd_offset = read_u32_le(&zip_bytes[eocd + 16]);
  size_t pos = cd_offset;
  for (uint16_t idx = 0; idx < total_entries; ++idx) {
    if (pos + 46 > zip_bytes.size()) break;
    if (read_u32_le(&zip_bytes[pos]) != 0x02014B50u) break;
    uint16_t method = read_u16_le(&zip_bytes[pos + 10]);
    uint32_t comp_size = read_u32_le(&zip_bytes[pos + 20]);
    uint32_t uncomp_size = read_u32_le(&zip_bytes[pos + 24]);
    uint16_t name_len = read_u16_le(&zip_bytes[pos + 28]);
    uint16_t extra_len = read_u16_le(&zip_bytes[pos + 30]);
    uint16_t cmt_len = read_u16_le(&zip_bytes[pos + 32]);
    uint32_t local_off = read_u32_le(&zip_bytes[pos + 42]);
    if (pos + 46 + name_len > zip_bytes.size()) break;
    std::string name(reinterpret_cast<const char*>(&zip_bytes[pos + 46]), name_len);
    pos += 46 + name_len + extra_len + cmt_len;

    if (name.empty() || name.back() == '/') continue;
    if (local_off + 30 > zip_bytes.size()) continue;
    if (read_u32_le(&zip_bytes[local_off]) != 0x04034B50u) continue;
    uint16_t l_name_len = read_u16_le(&zip_bytes[local_off + 26]);
    uint16_t l_extra_len = read_u16_le(&zip_bytes[local_off + 28]);
    size_t data_start = static_cast<size_t>(local_off) + 30 + l_name_len + l_extra_len;
    if (data_start + comp_size > zip_bytes.size()) continue;

    if (method == 0) {
      files_out[name] = std::string(reinterpret_cast<const char*>(&zip_bytes[data_start]), comp_size);
    } else if (method == 8) {
      std::vector<uint8_t> out;
      size_t cap = std::max<size_t>(uncomp_size + 4096u, 32u * 1024u * 1024u);
      if (detail::inflate_raw(&zip_bytes[data_start], comp_size, out, cap)) {
        files_out[name] = std::string(reinterpret_cast<const char*>(out.data()), out.size());
      }
    }
  }
  return !files_out.empty();
}

inline void append_utf8_cp(std::string& out, uint32_t cp) {
  if (cp < 0x80) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

inline std::string decode_xml_entities(const std::string& in) {
  std::string out;
  out.reserve(in.size());
  for (size_t i = 0; i < in.size(); ++i) {
    if (in[i] == '&') {
      size_t semi = in.find(';', i + 1);
      if (semi != std::string::npos && semi - i <= 10) {
        std::string ent = in.substr(i + 1, semi - i - 1);
        if (ent == "amp") { out.push_back('&'); i = semi; continue; }
        if (ent == "lt") { out.push_back('<'); i = semi; continue; }
        if (ent == "gt") { out.push_back('>'); i = semi; continue; }
        if (ent == "quot") { out.push_back('"'); i = semi; continue; }
        if (ent == "apos") { out.push_back('\''); i = semi; continue; }
        if (!ent.empty() && ent[0] == '#') {
          try {
            uint32_t cp = (ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X'))
                            ? static_cast<uint32_t>(std::stoul(ent.substr(2), nullptr, 16))
                            : static_cast<uint32_t>(std::stoul(ent.substr(1), nullptr, 10));
            append_utf8_cp(out, cp);
            i = semi;
            continue;
          } catch (...) {}
        }
      }
    }
    out.push_back(in[i]);
  }
  return out;
}

inline std::string get_xml_attr(const std::string& attrs, const std::string& key) {
  std::string needle = key + "=";
  size_t pos = 0;
  while ((pos = attrs.find(needle, pos)) != std::string::npos) {
    if (pos == 0 || std::isspace(static_cast<unsigned char>(attrs[pos - 1]))) {
      size_t q = pos + needle.size();
      if (q < attrs.size() && (attrs[q] == '"' || attrs[q] == '\'')) {
        char quote = attrs[q];
        size_t endq = attrs.find(quote, q + 1);
        if (endq != std::string::npos) return attrs.substr(q + 1, endq - q - 1);
      }
    }
    pos += needle.size();
  }
  return "";
}

inline std::string extract_xml_tag_text(const std::string& block, const std::string& tag) {
  std::string open1 = "<" + tag + ">";
  std::string open2 = "<" + tag + " ";
  std::string close = "</" + tag + ">";
  std::string acc;
  size_t pos = 0;
  while (pos < block.size()) {
    size_t p1 = block.find(open1, pos);
    size_t p2 = block.find(open2, pos);
    size_t start = std::min(p1, p2);
    if (start == std::string::npos) break;
    size_t gt = block.find('>', start);
    if (gt == std::string::npos) break;
    if (gt > start && block[gt - 1] == '/') {
      pos = gt + 1;
      continue;
    }
    size_t end = block.find(close, gt + 1);
    if (end == std::string::npos) break;
    acc += decode_xml_entities(block.substr(gt + 1, end - gt - 1));
    pos = end + close.size();
  }
  return acc;
}

inline int col_ref_to_index(const std::string& ref) {
  int col = 0;
  bool any = false;
  for (char c : ref) {
    if (std::isalpha(static_cast<unsigned char>(c))) {
      any = true;
      col = col * 26 + (std::toupper(static_cast<unsigned char>(c)) - 'A' + 1);
    } else {
      break;
    }
  }
  return any ? (col - 1) : -1;
}

inline std::vector<std::string> parse_shared_strings_xml(const std::string& xml) {
  std::vector<std::string> sst;
  size_t pos = 0;
  while (true) {
    size_t p1 = xml.find("<si>", pos);
    size_t p2 = xml.find("<si ", pos);
    size_t s = std::min(p1, p2);
    if (s == std::string::npos) break;
    size_t gt = xml.find('>', s);
    if (gt == std::string::npos) break;
    size_t e = xml.find("</si>", gt + 1);
    if (e == std::string::npos) break;
    sst.push_back(extract_xml_tag_text(xml.substr(gt + 1, e - gt - 1), "t"));
    pos = e + 5;
  }
  return sst;
}

inline std::vector<std::vector<std::string>> parse_sheet_xml(const std::string& xml,
                                                             const std::vector<std::string>& sst) {
  std::vector<std::vector<std::string>> rows;
  size_t pos = 0;
  while (true) {
    size_t r1 = xml.find("<row ", pos);
    size_t r2 = xml.find("<row>", pos);
    size_t rstart = std::min(r1, r2);
    if (rstart == std::string::npos) break;
    size_t rgt = xml.find('>', rstart);
    if (rgt == std::string::npos) break;
    if (xml[rgt - 1] == '/') {
      pos = rgt + 1;
      continue;
    }
    size_t rend = xml.find("</row>", rgt + 1);
    if (rend == std::string::npos) break;
    std::string rbody = xml.substr(rgt + 1, rend - rgt - 1);
    pos = rend + 6;

    std::vector<std::string> row;
    size_t cpos = 0;
    int seq_col = 0;
    while (true) {
      size_t c1 = rbody.find("<c ", cpos);
      size_t c2 = rbody.find("<c>", cpos);
      size_t cstart = std::min(c1, c2);
      if (cstart == std::string::npos) break;
      size_t cgt = rbody.find('>', cstart);
      if (cgt == std::string::npos) break;
      std::string attrs = rbody.substr(cstart + 2, cgt - (cstart + 2));
      std::string cbody;
      if (rbody[cgt - 1] == '/') {
        cpos = cgt + 1;
      } else {
        size_t cend = rbody.find("</c>", cgt + 1);
        if (cend == std::string::npos) break;
        cbody = rbody.substr(cgt + 1, cend - cgt - 1);
        cpos = cend + 4;
      }

      int cidx = col_ref_to_index(get_xml_attr(attrs, "r"));
      if (cidx < 0) cidx = seq_col;
      seq_col = cidx + 1;

      std::string ctype = get_xml_attr(attrs, "t");
      std::string val;
      if (ctype == "inlineStr") {
        val = extract_xml_tag_text(cbody, "t");
      } else {
        val = extract_xml_tag_text(cbody, "v");
        if (ctype == "s" && !val.empty()) {
          try {
            size_t si = static_cast<size_t>(std::stoul(val));
            val = (si < sst.size()) ? sst[si] : "";
          } catch (...) {
            val.clear();
          }
        }
      }

      if (static_cast<size_t>(cidx) >= row.size()) {
        row.resize(static_cast<size_t>(cidx + 1));
      }
      row[static_cast<size_t>(cidx)] = trim_copy(val);
    }

    bool any_non_empty = false;
    for (const auto& cell : row) {
      if (!cell.empty()) { any_non_empty = true; break; }
    }
    if (any_non_empty) rows.push_back(std::move(row));
  }
  return rows;
}

inline bool parse_xlsx_bytes(const std::vector<uint8_t>& zip_bytes,
                             std::vector<std::vector<std::string>>& rows_out,
                             std::string& err_out) {
  rows_out.clear();
  std::unordered_map<std::string, std::string> files;
  if (!read_zip_entries(zip_bytes, files, err_out)) return false;

  std::vector<std::string> sst;
  if (auto it = files.find("xl/sharedStrings.xml"); it != files.end()) {
    sst = parse_shared_strings_xml(it->second);
  }

  std::string sheet_xml;
  if (auto it = files.find("xl/worksheets/sheet1.xml"); it != files.end()) {
    sheet_xml = it->second;
  } else {
    for (const auto& [name, content] : files) {
      if (name.rfind("xl/worksheets/sheet", 0) == 0 && name.size() > 4 && name.substr(name.size() - 4) == ".xml") {
        sheet_xml = content;
        break;
      }
    }
  }
  if (sheet_xml.empty()) {
    err_out = "لم يتم العثور على ورقة بيانات صالحة داخل ملف الإكسل.";
    return false;
  }
  rows_out = parse_sheet_xml(sheet_xml, sst);
  return true;
}

inline std::vector<std::vector<std::string>> parse_csv_rows(const std::string& content_in) {
  std::string content = content_in;
  if (content.size() >= 3 &&
      static_cast<unsigned char>(content[0]) == 0xEF &&
      static_cast<unsigned char>(content[1]) == 0xBB &&
      static_cast<unsigned char>(content[2]) == 0xBF) {
    content = content.substr(3);
  }

  // Detect delimiter from first non-empty line (, vs ; vs \t)
  char delim = ',';
  {
    size_t nl = content.find('\n');
    std::string head = (nl == std::string::npos) ? content : content.substr(0, nl);
    size_t commas = 0, semis = 0, tabs = 0;
    for (char c : head) {
      if (c == ',') ++commas;
      else if (c == ';') ++semis;
      else if (c == '\t') ++tabs;
    }
    if (tabs > commas && tabs >= semis) delim = '\t';
    else if (semis > commas) delim = ';';
  }

  std::vector<std::vector<std::string>> rows;
  size_t pos = 0;
  while (pos < content.size()) {
    size_t nl = content.find('\n', pos);
    std::string line = (nl == std::string::npos) ? content.substr(pos) : content.substr(pos, nl - pos);
    pos = (nl == std::string::npos) ? content.size() : (nl + 1);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (trim_copy(line).empty()) continue;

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
      } else if (c == delim && !in_quotes) {
        cells.push_back(trim_copy(cur));
        cur.clear();
      } else {
        cur.push_back(c);
      }
    }
    cells.push_back(trim_copy(cur));
    rows.push_back(std::move(cells));
  }
  return rows;
}

inline std::vector<uint8_t> build_store_zip(const std::vector<std::pair<std::string, std::string>>& entries) {
  std::vector<uint8_t> out;
  struct CentralMeta {
    std::string name;
    uint32_t crc;
    uint32_t size;
    uint32_t offset;
  };
  std::vector<CentralMeta> metas;
  metas.reserve(entries.size());

  for (const auto& [name, content] : entries) {
    uint32_t off = static_cast<uint32_t>(out.size());
    uint32_t sz = static_cast<uint32_t>(content.size());
    uint32_t crc = crc32_bytes(reinterpret_cast<const uint8_t*>(content.data()), content.size());
    write_u32_le(out, 0x04034B50u);
    write_u16_le(out, 20);
    write_u16_le(out, 0x0800u); // UTF-8 filename flag
    write_u16_le(out, 0);       // Method 0: STORE
    write_u16_le(out, 0);
    write_u16_le(out, 0);
    write_u32_le(out, crc);
    write_u32_le(out, sz);
    write_u32_le(out, sz);
    write_u16_le(out, static_cast<uint16_t>(name.size()));
    write_u16_le(out, 0);
    out.insert(out.end(), name.begin(), name.end());
    out.insert(out.end(), content.begin(), content.end());
    metas.push_back({name, crc, sz, off});
  }

  uint32_t cd_start = static_cast<uint32_t>(out.size());
  for (const auto& m : metas) {
    write_u32_le(out, 0x02014B50u);
    write_u16_le(out, 20);
    write_u16_le(out, 20);
    write_u16_le(out, 0x0800u);
    write_u16_le(out, 0);
    write_u16_le(out, 0);
    write_u16_le(out, 0);
    write_u32_le(out, m.crc);
    write_u32_le(out, m.size);
    write_u32_le(out, m.size);
    write_u16_le(out, static_cast<uint16_t>(m.name.size()));
    write_u16_le(out, 0);
    write_u16_le(out, 0);
    write_u16_le(out, 0);
    write_u16_le(out, 0);
    write_u32_le(out, 0);
    write_u32_le(out, m.offset);
    out.insert(out.end(), m.name.begin(), m.name.end());
  }

  uint32_t cd_size = static_cast<uint32_t>(out.size()) - cd_start;
  write_u32_le(out, 0x06054B50u);
  write_u16_le(out, 0);
  write_u16_le(out, 0);
  write_u16_le(out, static_cast<uint16_t>(metas.size()));
  write_u16_le(out, static_cast<uint16_t>(metas.size()));
  write_u32_le(out, cd_size);
  write_u32_le(out, cd_start);
  write_u16_le(out, 0);
  return out;
}

struct PortalSheetData {
  std::string portal_user;
  std::string portal_password;
  std::string gmail_email;
  std::string gmail_password;

  bool has_any() const {
    return !portal_user.empty() || !portal_password.empty() ||
           !gmail_email.empty() || !gmail_password.empty();
  }
};

struct ImportedClientRow {
  std::string client_name;
  std::string file_number;
  std::string file_sub;
  std::string tax_number;
  std::string commercial_register;
  std::string national_id;
  std::string address;
  std::string tax_office;
  std::string legal_entity;
  std::string activity;
  std::string phone;
  std::string contact_person;
  std::string notes;
  PortalSheetData tax_portal;
  PortalSheetData sab_portal;
  PortalSheetData einvoice_portal;
};

inline std::string xml_escape(const std::string& in) {
  std::string out;
  out.reserve(in.size() + 16);
  for (char c : in) {
    unsigned char uc = static_cast<unsigned char>(c);
    if (c == '&') out += "&amp;";
    else if (c == '<') out += "&lt;";
    else if (c == '>') out += "&gt;";
    else if (c == '"') out += "&quot;";
    else if (c == '\'') out += "&apos;";
    else if (uc < 0x20 && uc != '\t' && uc != '\n' && uc != '\r') continue;
    else out.push_back(c);
  }
  return out;
}

inline std::string col_index_to_letters(int idx) {
  std::string res;
  int n = idx + 1;
  while (n > 0) {
    int rem = (n - 1) % 26;
    res.push_back(static_cast<char>('A' + rem));
    n = (n - 1) / 26;
  }
  std::reverse(res.begin(), res.end());
  return res;
}

inline std::string build_clients_workbook_styles_xml() {
  return
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
    "<styleSheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">"
    "<fonts count=\"2\">"
    "<font><sz val=\"11\"/><name val=\"Segoe UI\"/></font>"
    "<font><b/><sz val=\"11\"/><color rgb=\"FFFFFFFF\"/><name val=\"Segoe UI\"/></font>"
    "</fonts>"
    "<fills count=\"6\">"
    "<fill><patternFill patternType=\"none\"/></fill>"
    "<fill><patternFill patternType=\"gray125\"/></fill>"
    "<fill><patternFill patternType=\"solid\"><fgColor rgb=\"FF0B2247\"/><bgColor indexed=\"64\"/></patternFill></fill>"
    "<fill><patternFill patternType=\"solid\"><fgColor rgb=\"FF0F4C5C\"/><bgColor indexed=\"64\"/></patternFill></fill>"
    "<fill><patternFill patternType=\"solid\"><fgColor rgb=\"FF1E3A8A\"/><bgColor indexed=\"64\"/></patternFill></fill>"
    "<fill><patternFill patternType=\"solid\"><fgColor rgb=\"FF065F46\"/><bgColor indexed=\"64\"/></patternFill></fill>"
    "</fills>"
    "<borders count=\"2\">"
    "<border><left/><right/><top/><bottom/><diagonal/></border>"
    "<border><left style=\"thin\"/><right style=\"thin\"/><top style=\"thin\"/><bottom style=\"thin\"/><diagonal/></border>"
    "</borders>"
    "<cellStyleXfs count=\"1\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\"/></cellStyleXfs>"
    "<cellXfs count=\"6\">"
    "<xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\"/>"
    "<xf numFmtId=\"49\" fontId=\"1\" fillId=\"2\" borderId=\"1\" xfId=\"0\" applyFont=\"1\" applyFill=\"1\" applyBorder=\"1\" applyAlignment=\"1\"><alignment horizontal=\"center\" vertical=\"center\"/></xf>"
    "<xf numFmtId=\"49\" fontId=\"0\" fillId=\"0\" borderId=\"1\" xfId=\"0\" applyNumberFormat=\"1\" applyBorder=\"1\"/>"
    "<xf numFmtId=\"49\" fontId=\"1\" fillId=\"3\" borderId=\"1\" xfId=\"0\" applyFont=\"1\" applyFill=\"1\" applyBorder=\"1\" applyAlignment=\"1\"><alignment horizontal=\"center\" vertical=\"center\"/></xf>"
    "<xf numFmtId=\"49\" fontId=\"1\" fillId=\"4\" borderId=\"1\" xfId=\"0\" applyFont=\"1\" applyFill=\"1\" applyBorder=\"1\" applyAlignment=\"1\"><alignment horizontal=\"center\" vertical=\"center\"/></xf>"
    "<xf numFmtId=\"49\" fontId=\"1\" fillId=\"5\" borderId=\"1\" xfId=\"0\" applyFont=\"1\" applyFill=\"1\" applyBorder=\"1\" applyAlignment=\"1\"><alignment horizontal=\"center\" vertical=\"center\"/></xf>"
    "</cellXfs>"
    "</styleSheet>";
}

inline std::string build_legal_entity_comment_xml() {
  return
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
    "<comments xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">"
    "<authors><author>CLIENIX</author></authors>"
    "<commentList>"
    "<comment ref=\"I1\" authorId=\"0\">"
    "<text>"
    "<r><rPr><b/><sz val=\"10\"/><color rgb=\"FF0F172A\"/><rFont val=\"Segoe UI\"/></rPr>"
    "<t xml:space=\"preserve\">اختر رقم الكيان القانوني (من 1 إلى 9):\n"
    "1 = فردي\n"
    "2 = توصية بسيطة\n"
    "3 = تضامن\n"
    "4 = شركة واقع\n"
    "5 = واقع ورثة\n"
    "6 = ذات مسؤولية محدودة\n"
    "7 = شخص واحد\n"
    "8 = توصية بالأسهم\n"
    "9 = مساهمة</t>"
    "</r>"
    "</text>"
    "</comment>"
    "</commentList>"
    "</comments>";
}

inline std::string build_legal_entity_vml_drawing() {
  return
    "<xml xmlns:v=\"urn:schemas-microsoft-com:vml\" "
    "xmlns:o=\"urn:schemas-microsoft-com:office:office\" "
    "xmlns:x=\"urn:schemas-microsoft-com:office:excel\">"
    "<o:shapelayout v:ext=\"edit\"><o:idmap v:ext=\"edit\" data=\"1\"/></o:shapelayout>"
    "<v:shapetype id=\"_x0000_t202\" coordsize=\"21600,20200\" o:spt=\"202\" path=\"m,l,21600r21600,l21600,xe\">"
    "<v:stroke joinstyle=\"miter\"/><v:path gradientshapeok=\"t\" o:connecttype=\"rect\"/>"
    "</v:shapetype>"
    "<v:shape id=\"_x0000_s1025\" type=\"#_x0000_t202\" "
    "style=\"position:absolute;margin-left:620pt;margin-top:15pt;width:190pt;height:155pt;z-index:1;visibility:hidden\" "
    "fillcolor=\"#ffffe1\" o:insetmode=\"auto\">"
    "<v:fill color2=\"#ffffe1\"/>"
    "<v:shadow on=\"t\" color=\"black\" obscured=\"t\"/>"
    "<v:path o:connecttype=\"none\"/>"
    "<v:textbox style=\"mso-direction-alt:auto\"><div style=\"text-align:right\"></div></v:textbox>"
    "<x:ClientData ObjectType=\"Note\">"
    "<x:MoveWithCells/>"
    "<x:SizeWithCells/>"
    "<x:Anchor>9, 15, 0, 10, 12, 60, 10, 20</x:Anchor>"
    "<x:AutoFill>False</x:AutoFill>"
    "<x:Row>0</x:Row>"
    "<x:Column>8</x:Column>"
    "</x:ClientData>"
    "</v:shape>"
    "</xml>";
}

inline std::string build_sheet1_comments_rels() {
  return
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
    "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
    "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/vmlDrawing\" Target=\"../drawings/vmlDrawing1.vml\"/>"
    "<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/comments\" Target=\"../comments1.xml\"/>"
    "</Relationships>";
}

inline std::vector<uint8_t> generate_clients_xlsx_bytes(const std::vector<ImportedClientRow>& rows) {
  const std::string content_types =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
    "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
    "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
    "<Default Extension=\"vml\" ContentType=\"application/vnd.openxmlformats-officedocument.vmlDrawing\"/>"
    "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
    "<Override PartName=\"/xl/workbook.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml\"/>"
    "<Override PartName=\"/xl/worksheets/sheet1.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/>"
    "<Override PartName=\"/xl/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.styles+xml\"/>"
    "<Override PartName=\"/xl/comments1.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.comments+xml\"/>"
    "</Types>";

  const std::string rels_root =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
    "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
    "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"xl/workbook.xml\"/>"
    "</Relationships>";

  const std::string workbook =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
    "<workbook xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\" "
    "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">"
    "<sheets><sheet name=\"العملاء\" sheetId=\"1\" r:id=\"rId1\"/></sheets>"
    "</workbook>";

  const std::string wb_rels =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
    "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
    "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet\" Target=\"worksheets/sheet1.xml\"/>"
    "<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" Target=\"styles.xml\"/>"
    "</Relationships>";

  const std::string styles = build_clients_workbook_styles_xml();

  std::string sheet1 =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
    "<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\" "
    "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">"
    "<sheetViews><sheetView rightToLeft=\"1\" workbookViewId=\"0\"/></sheetViews>"
    "<cols>"
    "<col min=\"1\" max=\"1\" width=\"28\" customWidth=\"1\"/>"
    "<col min=\"2\" max=\"2\" width=\"16\" customWidth=\"1\"/>"
    "<col min=\"3\" max=\"3\" width=\"14\" customWidth=\"1\"/>"
    "<col min=\"4\" max=\"4\" width=\"18\" customWidth=\"1\"/>"
    "<col min=\"5\" max=\"5\" width=\"18\" customWidth=\"1\"/>"
    "<col min=\"6\" max=\"6\" width=\"20\" customWidth=\"1\"/>"
    "<col min=\"7\" max=\"7\" width=\"26\" customWidth=\"1\"/>"
    "<col min=\"8\" max=\"8\" width=\"22\" customWidth=\"1\"/>"
    "<col min=\"9\" max=\"9\" width=\"20\" customWidth=\"1\"/>"
    "<col min=\"10\" max=\"10\" width=\"22\" customWidth=\"1\"/>"
    "<col min=\"11\" max=\"11\" width=\"18\" customWidth=\"1\"/>"
    "<col min=\"12\" max=\"12\" width=\"20\" customWidth=\"1\"/>"
    "<col min=\"13\" max=\"13\" width=\"26\" customWidth=\"1\"/>"
    "<col min=\"14\" max=\"25\" width=\"26\" customWidth=\"1\"/>"
    "</cols>"
    "<sheetData>";

  const std::vector<std::string> headers = {
    "اسم العميل", "رقم الفصل (الملف)", "الرقم الفرعي", "رقم التسجيل", "رقم السجل", "الرقم القومي",
    "العنوان", "المأمورية التابع لها", "الكيان القانوني", "النشاط", "رقم التليفون", "المسؤول", "ملاحظات",
    "اسم مستخدم الضرائب العامة", "كلمة سر الضرائب العامة", "بريد الضرائب العامة", "كلمة سر بريد الضرائب العامة",
    "اسم مستخدم الساب", "كلمة سر الساب", "بريد الساب", "كلمة سر بريد الساب",
    "اسم مستخدم الفاتورة الإلكترونية", "كلمة سر الفاتورة الإلكترونية", "بريد الفاتورة الإلكترونية", "كلمة سر بريد الفاتورة الإلكترونية"
  };

  auto header_style_for = [](int c) -> const char* {
    if (c < 13) return "1";
    if (c < 17) return "3";
    if (c < 21) return "4";
    return "5";
  };

  sheet1 += "<row r=\"1\" ht=\"26\" customHeight=\"1\">";
  for (int c = 0; c < static_cast<int>(headers.size()); ++c) {
    sheet1 += "<c r=\"" + col_index_to_letters(c) + "1\" t=\"inlineStr\" s=\"" + header_style_for(c) + "\"><is><t>" + xml_escape(headers[static_cast<size_t>(c)]) + "</t></is></c>";
  }
  sheet1 += "</row>";

  int rnum = 2;
  for (const auto& cl : rows) {
    const std::vector<std::string> vals = {
      cl.client_name, cl.file_number, cl.file_sub, cl.tax_number, cl.commercial_register, cl.national_id,
      cl.address, cl.tax_office, cl.legal_entity, cl.activity, cl.phone, cl.contact_person, cl.notes,
      cl.tax_portal.portal_user, cl.tax_portal.portal_password, cl.tax_portal.gmail_email, cl.tax_portal.gmail_password,
      cl.sab_portal.portal_user, cl.sab_portal.portal_password, cl.sab_portal.gmail_email, cl.sab_portal.gmail_password,
      cl.einvoice_portal.portal_user, cl.einvoice_portal.portal_password, cl.einvoice_portal.gmail_email, cl.einvoice_portal.gmail_password
    };
    sheet1 += "<row r=\"" + std::to_string(rnum) + "\">";
    for (int c = 0; c < static_cast<int>(vals.size()); ++c) {
      sheet1 += "<c r=\"" + col_index_to_letters(c) + std::to_string(rnum) + "\" t=\"inlineStr\" s=\"2\"><is><t>" + xml_escape(vals[static_cast<size_t>(c)]) + "</t></is></c>";
    }
    sheet1 += "</row>";
    ++rnum;
  }
  sheet1 += "</sheetData><legacyDrawing r:id=\"rId1\"/></worksheet>";

  return build_store_zip({
    {"[Content_Types].xml", content_types},
    {"_rels/.rels", rels_root},
    {"xl/workbook.xml", workbook},
    {"xl/_rels/workbook.xml.rels", wb_rels},
    {"xl/styles.xml", styles},
    {"xl/comments1.xml", build_legal_entity_comment_xml()},
    {"xl/drawings/vmlDrawing1.vml", build_legal_entity_vml_drawing()},
    {"xl/worksheets/_rels/sheet1.xml.rels", build_sheet1_comments_rels()},
    {"xl/worksheets/sheet1.xml", sheet1},
  });
}

inline std::vector<uint8_t> generate_clients_template_xlsx_bytes() {
  const std::string content_types =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
    "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
    "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
    "<Default Extension=\"vml\" ContentType=\"application/vnd.openxmlformats-officedocument.vmlDrawing\"/>"
    "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
    "<Override PartName=\"/xl/workbook.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml\"/>"
    "<Override PartName=\"/xl/worksheets/sheet1.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/>"
    "<Override PartName=\"/xl/styles.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.styles+xml\"/>"
    "<Override PartName=\"/xl/comments1.xml\" ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.comments+xml\"/>"
    "</Types>";

  const std::string rels_root =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
    "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
    "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" Target=\"xl/workbook.xml\"/>"
    "</Relationships>";

  const std::string workbook =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
    "<workbook xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\" "
    "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">"
    "<sheets><sheet name=\"العملاء\" sheetId=\"1\" r:id=\"rId1\"/></sheets>"
    "</workbook>";

  const std::string wb_rels =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
    "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
    "<Relationship Id=\"rId1\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet\" Target=\"worksheets/sheet1.xml\"/>"
    "<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" Target=\"styles.xml\"/>"
    "</Relationships>";

  const std::string styles = build_clients_workbook_styles_xml();

  // 11 core client columns + 12 electronic portal columns (General Tax, SAB, E-Invoice)
  const std::vector<std::string> headers = {
    "اسم العميل", "رقم الفصل (الملف)", "الرقم الفرعي", "رقم التسجيل", "رقم السجل", "الرقم القومي", "العنوان", "المأمورية التابع لها", "الكيان القانوني (1-9)", "النشاط", "رقم التليفون",
    "اسم مستخدم الضرائب العامة", "كلمة سر الضرائب العامة", "بريد الضرائب العامة", "كلمة سر بريد الضرائب العامة",
    "اسم مستخدم الساب", "كلمة سر الساب", "بريد الساب", "كلمة سر بريد الساب",
    "اسم مستخدم الفاتورة الإلكترونية", "كلمة سر الفاتورة الإلكترونية", "بريد الفاتورة الإلكترونية", "كلمة سر بريد الفاتورة الإلكترونية"
  };

  auto header_style_for = [](int c) -> const char* {
    if (c < 11) return "1";
    if (c < 15) return "3";
    if (c < 19) return "4";
    return "5";
  };

  std::string sheet1 =
    "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>"
    "<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\" "
    "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">"
    "<sheetViews><sheetView rightToLeft=\"1\" workbookViewId=\"0\"/></sheetViews>"
    "<cols>"
    "<col min=\"1\" max=\"1\" width=\"28\" customWidth=\"1\"/>"
    "<col min=\"2\" max=\"2\" width=\"18\" customWidth=\"1\"/>"
    "<col min=\"3\" max=\"3\" width=\"14\" customWidth=\"1\"/>"
    "<col min=\"4\" max=\"4\" width=\"18\" customWidth=\"1\"/>"
    "<col min=\"5\" max=\"5\" width=\"18\" customWidth=\"1\"/>"
    "<col min=\"6\" max=\"6\" width=\"20\" customWidth=\"1\"/>"
    "<col min=\"7\" max=\"7\" width=\"26\" customWidth=\"1\"/>"
    "<col min=\"8\" max=\"8\" width=\"22\" customWidth=\"1\"/>"
    "<col min=\"9\" max=\"9\" width=\"22\" customWidth=\"1\"/>"
    "<col min=\"10\" max=\"10\" width=\"22\" customWidth=\"1\"/>"
    "<col min=\"11\" max=\"11\" width=\"18\" customWidth=\"1\"/>"
    "<col min=\"12\" max=\"23\" width=\"26\" customWidth=\"1\"/>"
    "</cols>"
    "<sheetData>"
    "<row r=\"1\" ht=\"26\" customHeight=\"1\">";

  for (int c = 0; c < static_cast<int>(headers.size()); ++c) {
    sheet1 += "<c r=\"" + col_index_to_letters(c) + "1\" t=\"inlineStr\" s=\"" + header_style_for(c) + "\"><is><t>" + xml_escape(headers[static_cast<size_t>(c)]) + "</t></is></c>";
  }
  sheet1 += "</row><row r=\"2\">";
  for (int c = 0; c < static_cast<int>(headers.size()); ++c) {
    sheet1 += "<c r=\"" + col_index_to_letters(c) + "2\" t=\"inlineStr\" s=\"2\"><is><t></t></is></c>";
  }
  sheet1 += "</row></sheetData><legacyDrawing r:id=\"rId1\"/></worksheet>";

  return build_store_zip({
    {"[Content_Types].xml", content_types},
    {"_rels/.rels", rels_root},
    {"xl/workbook.xml", workbook},
    {"xl/_rels/workbook.xml.rels", wb_rels},
    {"xl/styles.xml", styles},
    {"xl/comments1.xml", build_legal_entity_comment_xml()},
    {"xl/drawings/vmlDrawing1.vml", build_legal_entity_vml_drawing()},
    {"xl/worksheets/_rels/sheet1.xml.rels", build_sheet1_comments_rels()},
    {"xl/worksheets/sheet1.xml", sheet1},
  });
}

struct PortalColumnIndices {
  int user = -1;
  int password = -1;
  int email = -1;
  int email_password = -1;
};

struct ClientSheetColumnMap {
  int name = 0;
  int file = 1;
  int file_sub = -1;
  int tax = 2;
  int comm = 3;
  int national_id = -1;
  int address = 4;
  int tax_office = -1;
  int legal_entity = -1;
  int activity = 5;
  int phone = 6;
  int contact = -1;
  int notes = -1;
  PortalColumnIndices tax_portal;
  PortalColumnIndices sab_portal;
  PortalColumnIndices einvoice_portal;
  bool has_header = false;
};

inline ClientSheetColumnMap detect_client_sheet_columns(const std::vector<std::string>& header) {
  ClientSheetColumnMap m;
  auto match_any = [](const std::string& cell, std::initializer_list<const char*> keys) {
    std::string lc = lower_ascii(trim_copy(cell));
    for (const char* k : keys) {
      if (lc.find(k) != std::string::npos) return true;
    }
    return false;
  };

  int matched = 0;
  ClientSheetColumnMap det;
  det.name = det.file = det.file_sub = det.tax = det.comm = det.national_id = det.address = det.tax_office = det.legal_entity = det.activity = det.phone = det.contact = det.notes = -1;
  for (int i = 0; i < static_cast<int>(header.size()); ++i) {
    const std::string& h = header[static_cast<size_t>(i)];

    // Match electronic portal columns FIRST so they never collide with core client fields
    const bool has_mail = match_any(h, {"بريد", "ايميل", "إيميل", "جيميل", "mail", "email", "gmail"});
    const bool has_pass = match_any(h, {"كلمة سر", "كلمه سر", "كلمة المرور", "كلمه المرور", "باسورد", "باسوورد", "pass", "pwd"});
    const bool has_user = match_any(h, {"مستخدم", "user"});

    PortalColumnIndices* portal_dst = nullptr;
    if ((match_any(h, {"الضرائب العامة", "ضرائب عامة", "الضرائب", "ضرائب", "tax_portal"}) ||
         (match_any(h, {"tax"}) && (has_mail || has_pass || has_user))) &&
        !match_any(h, {"مأمورية", "المأمورية", "tax_office", "tax office"})) {
      portal_dst = &det.tax_portal;
    } else if (match_any(h, {"الساب", "ساب", "sab", "sap"})) {
      portal_dst = &det.sab_portal;
    } else if (match_any(h, {"الفاتورة", "فاتورة", "einvoice", "e-invoice"})) {
      portal_dst = &det.einvoice_portal;
    }

    if (portal_dst != nullptr && (has_mail || has_pass || has_user)) {
      if (has_mail && has_pass && portal_dst->email_password < 0) {
        portal_dst->email_password = i;
        ++matched;
        continue;
      }
      if (has_mail && !has_pass && portal_dst->email < 0) {
        portal_dst->email = i;
        ++matched;
        continue;
      }
      if (has_pass && !has_mail && portal_dst->password < 0) {
        portal_dst->password = i;
        ++matched;
        continue;
      }
      if (has_user && !has_mail && !has_pass && portal_dst->user < 0) {
        portal_dst->user = i;
        ++matched;
        continue;
      }
    }

    if (det.name < 0 && match_any(h, {"اسم العميل", "العميل", "client_name", "name"})) { det.name = i; ++matched; }
    else if (det.file_sub < 0 && match_any(h, {"الرقم الفرعي", "رقم فرعي", "الفرعي", "فرعي", "file_sub", "sub"})) { det.file_sub = i; ++matched; }
    else if (det.file < 0 && match_any(h, {"رقم الفصل", "فصل", "رقم الملف", "الملف", "file_number", "file"})) { det.file = i; ++matched; }
    else if (det.tax_office < 0 && match_any(h, {"المأمورية التابع لها", "المأمورية", "مأمورية", "مامورية", "tax_office", "tax office"})) { det.tax_office = i; ++matched; }
    else if (det.legal_entity < 0 && match_any(h, {"الكيان القانوني", "الشكل القانوني", "الكيان", "legal_entity", "legal entity"})) { det.legal_entity = i; ++matched; }
    else if (det.tax < 0 && match_any(h, {"رقم التسجيل", "التسجيل الضريبي", "الضريبي", "tax"})) { det.tax = i; ++matched; }
    else if (det.comm < 0 && match_any(h, {"رقم السجل", "السجل التجاري", "السجل", "commercial"})) { det.comm = i; ++matched; }
    else if (det.national_id < 0 && match_any(h, {"الرقم القومي", "الرقم القومى", "رقم قومي", "رقم قومى", "قومي", "قومى", "national_id", "national id"})) { det.national_id = i; ++matched; }
    else if (det.address < 0 && match_any(h, {"العنوان", "address"})) { det.address = i; ++matched; }
    else if (det.activity < 0 && match_any(h, {"النشاط", "activity"})) { det.activity = i; ++matched; }
    else if (det.phone < 0 && match_any(h, {"التليفون", "الهاتف", "الموبايل", "phone"})) { det.phone = i; ++matched; }
    else if (det.contact < 0 && match_any(h, {"المسؤول", "جهة الاتصال", "contact"})) { det.contact = i; ++matched; }
    else if (det.notes < 0 && match_any(h, {"ملاحظات", "notes"})) { det.notes = i; ++matched; }
  }
  if (matched >= 2 && det.name >= 0 && det.file >= 0) {
    det.has_header = true;
    return det;
  }
  return m;
}

inline ImportedClientRow map_client_row(const std::vector<std::string>& cols, const ClientSheetColumnMap& m) {
  auto get = [&](int idx) -> std::string {
    if (idx < 0 || static_cast<size_t>(idx) >= cols.size()) return "";
    return trim_copy(cols[static_cast<size_t>(idx)]);
  };
  ImportedClientRow r;
  r.client_name = get(m.name);
  r.file_number = get(m.file);
  r.file_sub = get(m.file_sub);
  r.tax_number = get(m.tax);
  r.commercial_register = get(m.comm);
  r.national_id = get(m.national_id);
  r.address = get(m.address);
  r.tax_office = get(m.tax_office);
  r.legal_entity = get(m.legal_entity);
  r.activity = get(m.activity);
  r.phone = get(m.phone);
  r.contact_person = get(m.contact);
  r.notes = get(m.notes);

  auto read_portal = [&](const PortalColumnIndices& idx) -> PortalSheetData {
    PortalSheetData p;
    p.portal_user = get(idx.user);
    p.portal_password = get(idx.password);
    p.gmail_email = get(idx.email);
    p.gmail_password = get(idx.email_password);
    return p;
  };
  r.tax_portal = read_portal(m.tax_portal);
  r.sab_portal = read_portal(m.sab_portal);
  r.einvoice_portal = read_portal(m.einvoice_portal);

  // Support "105/2" shorthand inside file_number when no separate sub column exists
  if (r.file_sub.empty()) {
    size_t slash = r.file_number.find('/');
    if (slash != std::string::npos) {
      r.file_sub = trim_copy(r.file_number.substr(slash + 1));
      r.file_number = trim_copy(r.file_number.substr(0, slash));
    }
  }
  return r;
}

inline bool parse_docx_preview_text(const std::vector<uint8_t>& zip_bytes,
                                    std::string& text_out,
                                    std::string& err_out) {
  text_out.clear();
  std::unordered_map<std::string, std::string> files;
  if (!read_zip_entries(zip_bytes, files, err_out)) return false;

  auto it = files.find("word/document.xml");
  if (it == files.end()) {
    err_out = "لم يتم العثور على محتوى نصي داخل ملف Word (.docx).";
    return false;
  }

  const std::string& xml = it->second;
  size_t pos = 0;
  std::vector<std::string> lines;
  while (true) {
    size_t p1 = xml.find("<w:p>", pos);
    size_t p2 = xml.find("<w:p ", pos);
    size_t pstart = std::min(p1, p2);
    if (pstart == std::string::npos) break;
    size_t pgt = xml.find('>', pstart);
    if (pgt == std::string::npos) break;
    if (xml[pgt - 1] == '/') {
      pos = pgt + 1;
      continue;
    }
    size_t pend = xml.find("</w:p>", pgt + 1);
    if (pend == std::string::npos) break;
    std::string pbody = xml.substr(pgt + 1, pend - pgt - 1);
    pos = pend + 6;

    std::string line;
    size_t rpos = 0;
    while (rpos < pbody.size()) {
      size_t lt = pbody.find('<', rpos);
      if (lt == std::string::npos) break;
      size_t gt = pbody.find('>', lt);
      if (gt == std::string::npos) break;
      std::string tag = pbody.substr(lt + 1, gt - lt - 1);
      if (tag == "w:t" || tag.rfind("w:t ", 0) == 0) {
        if (pbody[gt - 1] != '/') {
          size_t tend = pbody.find("</w:t>", gt + 1);
          if (tend != std::string::npos) {
            line += decode_xml_entities(pbody.substr(gt + 1, tend - gt - 1));
            rpos = tend + 6;
            continue;
          }
        }
      } else if (tag.rfind("w:tab", 0) == 0) {
        line.push_back('\t');
      } else if (tag.rfind("w:br", 0) == 0 || tag.rfind("w:cr", 0) == 0) {
        line.push_back('\n');
      }
      rpos = gt + 1;
    }
    std::string trimmed = trim_copy(line);
    if (!trimmed.empty()) lines.push_back(std::move(line));
  }

  for (size_t i = 0; i < lines.size(); ++i) {
    if (i > 0) text_out.push_back('\n');
    text_out += lines[i];
  }
  return true;
}

// ==================== STREAMING FULL-ARCHIVE ZIP BACKUP & RESTORE ====================

inline bool sanitize_zip_rel_path(const std::string& raw, std::string& clean_out) {
  clean_out.clear();
  std::string s;
  s.reserve(raw.size());
  for (char c : raw) {
    if (c == '\0') return false;
    s.push_back(c == '\\' ? '/' : c);
  }
  if (s.find(':') != std::string::npos) return false;

  std::vector<std::string> parts;
  size_t i = 0;
  while (i < s.size()) {
    while (i < s.size() && s[i] == '/') ++i;
    if (i >= s.size()) break;
    size_t j = s.find('/', i);
    std::string seg = (j == std::string::npos) ? s.substr(i) : s.substr(i, j - i);
    i = (j == std::string::npos) ? s.size() : (j + 1);
    if (seg.empty() || seg == ".") continue;
    if (seg == "..") return false;
    parts.push_back(std::move(seg));
  }
  if (parts.empty()) return false;
  for (size_t k = 0; k < parts.size(); ++k) {
    if (k > 0) clean_out.push_back('/');
    clean_out += parts[k];
  }
  return true;
}

struct ZipStreamSource {
  std::string entry_name;
  bool is_file = false;
  std::filesystem::path disk_path;
  std::string memory_bytes;
};

inline bool write_store_zip_to_file(const std::filesystem::path& dest_zip,
                                    const std::vector<ZipStreamSource>& entries,
                                    std::string& err_out) {
  namespace fs = std::filesystem;
  err_out.clear();
  if (entries.size() > 65535u) {
    err_out = "عدد الملفات يتجاوز الحد الأقصى لحزمة ZIP الواحدة (65535).";
    return false;
  }

  std::error_code ec;
  if (dest_zip.has_parent_path()) {
    fs::create_directories(dest_zip.parent_path(), ec);
  }
  fs::path tmp_zip = dest_zip;
  tmp_zip += ".tmp";

  {
    std::ofstream out(tmp_zip, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
      err_out = "تعذر فتح ملف النسخة الاحتياطية للكتابة.";
      return false;
    }

    struct CdRec {
      std::string name;
      uint32_t crc;
      uint32_t size;
      uint32_t offset;
    };
    std::vector<CdRec> cds;
    cds.reserve(entries.size());
    std::vector<uint8_t> buf(65536);

    for (const auto& src : entries) {
      std::string clean_name;
      if (!sanitize_zip_rel_path(src.entry_name, clean_name) || clean_name.size() > 65535u) continue;

      std::streampos pos_now = out.tellp();
      if (pos_now < 0 || static_cast<uint64_t>(pos_now) > 0xFFFFFF00ULL) {
        out.close();
        fs::remove(tmp_zip, ec);
        err_out = "حجم النسخة الاحتياطية يتجاوز الحد القياسي لحزمة ZIP (4 جيجابايت).";
        return false;
      }
      uint32_t local_off = static_cast<uint32_t>(pos_now);

      std::vector<uint8_t> lh;
      lh.reserve(30 + clean_name.size());
      write_u32_le(lh, 0x04034B50u);
      write_u16_le(lh, 20);
      write_u16_le(lh, 0x0800u); // UTF-8 filename flag
      write_u16_le(lh, 0);       // Method 0: STORE
      write_u16_le(lh, 0);
      write_u16_le(lh, 0);
      write_u32_le(lh, 0);       // CRC placeholder
      write_u32_le(lh, 0);       // CompSize placeholder
      write_u32_le(lh, 0);       // UncompSize placeholder
      write_u16_le(lh, static_cast<uint16_t>(clean_name.size()));
      write_u16_le(lh, 0);
      out.write(reinterpret_cast<const char*>(lh.data()), static_cast<std::streamsize>(lh.size()));
      out.write(clean_name.data(), static_cast<std::streamsize>(clean_name.size()));

      uint32_t running_crc = 0xFFFFFFFFu;
      uint64_t entry_sz = 0;

      if (src.is_file) {
        std::ifstream fin(src.disk_path, std::ios::binary);
        if (!fin.is_open()) {
          out.close();
          fs::remove(tmp_zip, ec);
          err_out = "تعذر قراءة أحد الملفات الممسوحة أثناء الضغط.";
          return false;
        }
        while (fin) {
          fin.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
          std::streamsize got = fin.gcount();
          if (got <= 0) break;
          entry_sz += static_cast<uint64_t>(got);
          if (entry_sz > 0xFFFFFFFFULL) {
            out.close();
            fs::remove(tmp_zip, ec);
            err_out = "أحد الملفات يتجاوز 4 جيجابايت.";
            return false;
          }
          running_crc = crc32_update(running_crc, buf.data(), static_cast<size_t>(got));
          out.write(reinterpret_cast<const char*>(buf.data()), got);
          if (!out) break;
        }
      } else {
        entry_sz = static_cast<uint64_t>(src.memory_bytes.size());
        running_crc = crc32_update(
          running_crc,
          reinterpret_cast<const uint8_t*>(src.memory_bytes.data()),
          src.memory_bytes.size());
        if (!src.memory_bytes.empty()) {
          out.write(src.memory_bytes.data(), static_cast<std::streamsize>(src.memory_bytes.size()));
        }
      }

      if (!out) {
        out.close();
        fs::remove(tmp_zip, ec);
        err_out = "حدث خطأ أثناء الكتابة على القرص.";
        return false;
      }

      uint32_t final_crc = ~running_crc;
      uint32_t final_sz = static_cast<uint32_t>(entry_sz);
      std::streampos end_data_pos = out.tellp();
      out.seekp(static_cast<std::streamoff>(local_off) + 14, std::ios::beg);
      std::vector<uint8_t> patch;
      write_u32_le(patch, final_crc);
      write_u32_le(patch, final_sz);
      write_u32_le(patch, final_sz);
      out.write(reinterpret_cast<const char*>(patch.data()), static_cast<std::streamsize>(patch.size()));
      out.seekp(end_data_pos, std::ios::beg);

      cds.push_back({std::move(clean_name), final_crc, final_sz, local_off});
    }

    std::streampos cd_start_pos = out.tellp();
    if (cd_start_pos < 0 || static_cast<uint64_t>(cd_start_pos) > 0xFFFFFFFFULL) {
      out.close();
      fs::remove(tmp_zip, ec);
      err_out = "حجم النسخة الاحتياطية يتجاوز الحد المسموح.";
      return false;
    }
    uint32_t cd_start = static_cast<uint32_t>(cd_start_pos);

    for (const auto& m : cds) {
      std::vector<uint8_t> ch;
      ch.reserve(46);
      write_u32_le(ch, 0x02014B50u);
      write_u16_le(ch, 20);
      write_u16_le(ch, 20);
      write_u16_le(ch, 0x0800u);
      write_u16_le(ch, 0);
      write_u16_le(ch, 0);
      write_u16_le(ch, 0);
      write_u32_le(ch, m.crc);
      write_u32_le(ch, m.size);
      write_u32_le(ch, m.size);
      write_u16_le(ch, static_cast<uint16_t>(m.name.size()));
      write_u16_le(ch, 0);
      write_u16_le(ch, 0);
      write_u16_le(ch, 0);
      write_u16_le(ch, 0);
      write_u32_le(ch, 0);
      write_u32_le(ch, m.offset);
      out.write(reinterpret_cast<const char*>(ch.data()), static_cast<std::streamsize>(ch.size()));
      out.write(m.name.data(), static_cast<std::streamsize>(m.name.size()));
    }

    std::streampos cd_end_pos = out.tellp();
    uint32_t cd_size = static_cast<uint32_t>(cd_end_pos - cd_start_pos);
    std::vector<uint8_t> eocd;
    eocd.reserve(22);
    write_u32_le(eocd, 0x06054B50u);
    write_u16_le(eocd, 0);
    write_u16_le(eocd, 0);
    write_u16_le(eocd, static_cast<uint16_t>(cds.size()));
    write_u16_le(eocd, static_cast<uint16_t>(cds.size()));
    write_u32_le(eocd, cd_size);
    write_u32_le(eocd, cd_start);
    write_u16_le(eocd, 0);
    out.write(reinterpret_cast<const char*>(eocd.data()), static_cast<std::streamsize>(eocd.size()));
    out.flush();
    if (!out) {
      out.close();
      fs::remove(tmp_zip, ec);
      err_out = "تعذر إتمام كتابة حزمة ZIP.";
      return false;
    }
  }

  fs::rename(tmp_zip, dest_zip, ec);
  if (ec) {
    ec.clear();
    fs::remove(dest_zip, ec);
    ec.clear();
    fs::rename(tmp_zip, dest_zip, ec);
    if (ec) {
      fs::remove(tmp_zip, ec);
      err_out = "تعذر حفظ ملف النسخة الاحتياطية في المسار المحدد.";
      return false;
    }
  }
  return true;
}

struct ZipEntryInfo {
  std::string name;
  uint16_t method = 0;
  uint32_t crc = 0;
  uint32_t comp_size = 0;
  uint32_t uncomp_size = 0;
  uint64_t data_offset = 0;
};

inline bool list_zip_file_entries(const std::filesystem::path& src_zip,
                                  std::vector<ZipEntryInfo>& entries_out,
                                  std::string& err_out) {
  entries_out.clear();
  err_out.clear();
  std::ifstream in(src_zip, std::ios::binary | std::ios::ate);
  if (!in.is_open()) {
    err_out = "تعذر فتح ملف النسخة الاحتياطية (.zip).";
    return false;
  }
  std::streampos end_pos = in.tellg();
  if (end_pos < 22) {
    err_out = "ملف النسخة الاحتياطية غير مكتمل أو تالف.";
    return false;
  }
  uint64_t file_size = static_cast<uint64_t>(end_pos);
  uint64_t tail_len = (file_size > 65557ULL) ? 65557ULL : file_size;
  uint64_t tail_start = file_size - tail_len;
  in.seekg(static_cast<std::streamoff>(tail_start), std::ios::beg);
  std::vector<uint8_t> tail(static_cast<size_t>(tail_len));
  in.read(reinterpret_cast<char*>(tail.data()), static_cast<std::streamsize>(tail.size()));
  if (!in) {
    err_out = "تعذر قراءة تذييل حزمة ZIP.";
    return false;
  }

  size_t eocd = std::string::npos;
  for (size_t i = tail.size() - 22; ; --i) {
    if (tail[i] == 0x50 && tail[i + 1] == 0x4B && tail[i + 2] == 0x05 && tail[i + 3] == 0x06) {
      eocd = i;
      break;
    }
    if (i == 0) break;
  }
  if (eocd == std::string::npos) {
    err_out = "الملف المختار ليس بصيغة ZIP صالحة.";
    return false;
  }

  uint16_t total_entries = read_u16_le(&tail[eocd + 10]);
  uint32_t cd_size = read_u32_le(&tail[eocd + 12]);
  uint32_t cd_offset = read_u32_le(&tail[eocd + 16]);
  if (static_cast<uint64_t>(cd_offset) + static_cast<uint64_t>(cd_size) > file_size) {
    err_out = "فهرس ملف النسخة الاحتياطية غير صالح.";
    return false;
  }

  std::vector<uint8_t> cd(cd_size);
  in.seekg(static_cast<std::streamoff>(cd_offset), std::ios::beg);
  if (cd_size > 0) {
    in.read(reinterpret_cast<char*>(cd.data()), static_cast<std::streamsize>(cd.size()));
    if (!in) {
      err_out = "تعذر قراءة محتويات حزمة النسخة الاحتياطية.";
      return false;
    }
  }

  size_t pos = 0;
  for (uint16_t idx = 0; idx < total_entries; ++idx) {
    if (pos + 46 > cd.size()) break;
    if (read_u32_le(&cd[pos]) != 0x02014B50u) break;
    uint16_t method = read_u16_le(&cd[pos + 10]);
    uint32_t crc = read_u32_le(&cd[pos + 16]);
    uint32_t comp_size = read_u32_le(&cd[pos + 20]);
    uint32_t uncomp_size = read_u32_le(&cd[pos + 24]);
    uint16_t name_len = read_u16_le(&cd[pos + 28]);
    uint16_t extra_len = read_u16_le(&cd[pos + 30]);
    uint16_t cmt_len = read_u16_le(&cd[pos + 32]);
    uint32_t local_off = read_u32_le(&cd[pos + 42]);
    if (pos + 46 + name_len > cd.size()) break;
    std::string raw_name(reinterpret_cast<const char*>(&cd[pos + 46]), name_len);
    pos += 46 + name_len + extra_len + cmt_len;

    if (raw_name.empty() || raw_name.back() == '/') continue;
    std::string clean_name;
    if (!sanitize_zip_rel_path(raw_name, clean_name)) continue;
    if (static_cast<uint64_t>(local_off) + 30 > file_size) continue;

    uint8_t lh[30]{};
    in.seekg(static_cast<std::streamoff>(local_off), std::ios::beg);
    in.read(reinterpret_cast<char*>(lh), 30);
    if (!in || read_u32_le(lh) != 0x04034B50u) continue;
    uint16_t l_name_len = read_u16_le(&lh[26]);
    uint16_t l_extra_len = read_u16_le(&lh[28]);
    uint64_t data_off = static_cast<uint64_t>(local_off) + 30ULL + l_name_len + l_extra_len;
    if (data_off + comp_size > file_size) continue;

    ZipEntryInfo info;
    info.name = std::move(clean_name);
    info.method = method;
    info.crc = crc;
    info.comp_size = comp_size;
    info.uncomp_size = uncomp_size;
    info.data_offset = data_off;
    entries_out.push_back(std::move(info));
  }
  return !entries_out.empty();
}

inline bool extract_zip_entry_to_memory(const std::filesystem::path& src_zip,
                                        const ZipEntryInfo& info,
                                        std::string& out_str,
                                        std::string& err_out) {
  out_str.clear();
  err_out.clear();
  std::ifstream in(src_zip, std::ios::binary);
  if (!in.is_open()) {
    err_out = "تعذر فتح ملف ZIP.";
    return false;
  }
  in.seekg(static_cast<std::streamoff>(info.data_offset), std::ios::beg);
  std::vector<uint8_t> comp(info.comp_size);
  if (info.comp_size > 0) {
    in.read(reinterpret_cast<char*>(comp.data()), static_cast<std::streamsize>(comp.size()));
    if (!in) {
      err_out = "تعذر قراءة بيانات المدخل من ZIP.";
      return false;
    }
  }
  if (info.method == 0) {
    if (crc32_bytes(comp.data(), comp.size()) != info.crc) {
      err_out = "تلف بيانات داخل حزمة النسخة الاحتياطية (CRC mismatch).";
      return false;
    }
    out_str.assign(reinterpret_cast<const char*>(comp.data()), comp.size());
    return true;
  }
  if (info.method == 8) {
    std::vector<uint8_t> out;
    size_t cap = (info.uncomp_size + 4096u > 64u * 1024u * 1024u)
                   ? (info.uncomp_size + 4096u)
                   : (64u * 1024u * 1024u);
    if (!detail::inflate_raw(comp.data(), comp.size(), out, cap)) {
      err_out = "تعذر فك ضغط بيانات النسخة الاحتياطية.";
      return false;
    }
    if (crc32_bytes(out.data(), out.size()) != info.crc) {
      err_out = "تلف بيانات مفكوكة داخل حزمة النسخة الاحتياطية (CRC mismatch).";
      return false;
    }
    out_str.assign(reinterpret_cast<const char*>(out.data()), out.size());
    return true;
  }
  err_out = "طريقة ضغط غير مدعومة داخل حزمة ZIP.";
  return false;
}

inline bool extract_zip_entry_to_file(const std::filesystem::path& src_zip,
                                      const ZipEntryInfo& info,
                                      const std::filesystem::path& dest_file,
                                      std::string& err_out) {
  namespace fs = std::filesystem;
  err_out.clear();
  std::error_code ec;
  if (dest_file.has_parent_path()) {
    fs::create_directories(dest_file.parent_path(), ec);
  }

  if (info.method == 8) {
    std::string raw;
    if (!extract_zip_entry_to_memory(src_zip, info, raw, err_out)) return false;
    std::ofstream out(dest_file, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
      err_out = "تعذر كتابة الملف المستعاد على القرص.";
      return false;
    }
    if (!raw.empty()) out.write(raw.data(), static_cast<std::streamsize>(raw.size()));
    out.flush();
    return !out.fail();
  }

  if (info.method != 0) {
    err_out = "طريقة ضغط غير مدعومة.";
    return false;
  }

  std::ifstream in(src_zip, std::ios::binary);
  std::ofstream out(dest_file, std::ios::binary | std::ios::trunc);
  if (!in.is_open() || !out.is_open()) {
    err_out = "تعذر فتح المسار أثناء الاستعادة.";
    return false;
  }

  in.seekg(static_cast<std::streamoff>(info.data_offset), std::ios::beg);
  std::vector<uint8_t> buf(65536);
  uint32_t remaining = info.comp_size;
  uint32_t running_crc = 0xFFFFFFFFu;
  while (remaining > 0) {
    size_t want = (remaining < buf.size()) ? static_cast<size_t>(remaining) : buf.size();
    in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(want));
    std::streamsize got = in.gcount();
    if (got <= 0) {
      err_out = "نهاية غير متوقعة أثناء قراءة ملف من النسخة الاحتياطية.";
      return false;
    }
    running_crc = crc32_update(running_crc, buf.data(), static_cast<size_t>(got));
    out.write(reinterpret_cast<const char*>(buf.data()), got);
    if (!out) {
      err_out = "تعذر كتابة الملف المستعاد على القرص.";
      return false;
    }
    remaining -= static_cast<uint32_t>(got);
  }
  out.flush();
  if ((~running_crc) != info.crc) {
    err_out = "تلف أحد الملفات أثناء الاستعادة (CRC mismatch).";
    return false;
  }
  return true;
}

} // namespace clienix::xlsx_compat
