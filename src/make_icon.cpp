#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

struct Color {
  double r, g, b, a;
};

Color lerp_color(Color c1, Color c2, double t) {
  t = std::clamp(t, 0.0, 1.0);
  return {
    c1.r + (c2.r - c1.r) * t,
    c1.g + (c2.g - c1.g) * t,
    c1.b + (c2.b - c1.b) * t,
    c1.a + (c2.a - c1.a) * t
  };
}

double sd_rounded_box(double px, double py, double bx, double by, double r) {
  double dx = std::abs(px) - bx + r;
  double dy = std::abs(py) - by + r;
  double out = std::hypot(std::max(dx, 0.0), std::max(dy, 0.0));
  double in = std::min(std::max(dx, dy), 0.0);
  return out + in - r;
}

double sd_hexagon(double px, double py, double r) {
  const double kx = -0.866025404;
  const double ky = 0.5;
  const double kz = 0.577350269;
  px = std::abs(px);
  py = std::abs(py);
  double dot = 2.0 * std::min(kx * px + ky * py, 0.0);
  px -= dot * kx;
  py -= dot * ky;
  double clamped_x = std::clamp(px, -kz * r, kz * r);
  double d = std::hypot(px - clamped_x, py - r);
  return (py - r < 0.0) ? -d : d;
}

std::vector<uint8_t> build_dib_entry(int size) {
  // 40-byte BITMAPINFOHEADER + BGRA pixel array + 1bpp AND mask
  const uint32_t row_bytes = static_cast<uint32_t>(size) * 4;
  const uint32_t mask_stride = ((static_cast<uint32_t>(size) + 31) / 32) * 4;
  std::vector<uint8_t> dib(40 + row_bytes * size + mask_stride * size, 0);

  auto write_u32 = [&](size_t off, uint32_t v) {
    dib[off] = static_cast<uint8_t>(v & 0xFF);
    dib[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    dib[off + 2] = static_cast<uint8_t>((v >> 16) & 0xFF);
    dib[off + 3] = static_cast<uint8_t>((v >> 24) & 0xFF);
  };
  auto write_u16 = [&](size_t off, uint16_t v) {
    dib[off] = static_cast<uint8_t>(v & 0xFF);
    dib[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFF);
  };

  write_u32(0, 40);
  write_u32(4, static_cast<uint32_t>(size));
  write_u32(8, static_cast<uint32_t>(size * 2));
  write_u16(12, 1);
  write_u16(14, 32);
  write_u32(16, 0); // BI_RGB
  write_u32(20, row_bytes * size);

  const double aa = 1.6 / static_cast<double>(size);
  for (int y = 0; y < size; ++y) {
    int dib_y = size - 1 - y;
    for (int x = 0; x < size; ++x) {
      double nx = (static_cast<double>(x) + 0.5) / static_cast<double>(size) * 2.0 - 1.0;
      double ny = (static_cast<double>(y) + 0.5) / static_cast<double>(size) * 2.0 - 1.0;

      double tile_sd = sd_rounded_box(nx, ny, 0.90, 0.90, 0.24);
      double tile_cov = std::clamp(0.5 - tile_sd / aa, 0.0, 1.0);

      Color bg = lerp_color({4, 16, 36, 1}, {11, 34, 71, 1}, (nx + ny + 2.0) * 0.25);
      // Subtle cyan rim highlight
      double rim = std::exp(-std::abs(tile_sd + 0.02) * 35.0) * 0.35;
      bg = lerp_color(bg, {56, 189, 248, 1}, rim);

      // Outer hexagon emblem
      double hex_outer = sd_hexagon(nx, ny, 0.56);
      double hex_inner = sd_hexagon(nx, ny, 0.36);
      double ring_sd = std::max(hex_outer, -hex_inner);
      // Open a crisp C-shaped gap on the right to suggest CLIENIX prism
      if (nx > 0.14 && std::abs(ny) < 0.20) {
        double gap_sd = std::min(nx - 0.14, 0.20 - std::abs(ny));
        ring_sd = std::max(ring_sd, gap_sd);
      }
      double ring_cov = std::clamp(0.5 - ring_sd / aa, 0.0, 1.0);
      Color hex_col = lerp_color({14, 165, 233, 1}, {103, 232, 249, 1}, (0.5 - ny) * 0.8 + 0.3);

      // Center jewel diamond
      double center_sd = (std::abs(nx) + std::abs(ny)) * 0.7071 - 0.14;
      double center_cov = std::clamp(0.5 - center_sd / aa, 0.0, 1.0);

      Color col = bg;
      col = lerp_color(col, hex_col, ring_cov);
      col = lerp_color(col, {255, 255, 255, 1}, center_cov * 0.95);

      uint8_t a = static_cast<uint8_t>(std::clamp(tile_cov * 255.0, 0.0, 255.0));
      uint8_t r = static_cast<uint8_t>(std::clamp(col.r, 0.0, 255.0));
      uint8_t g = static_cast<uint8_t>(std::clamp(col.g, 0.0, 255.0));
      uint8_t b = static_cast<uint8_t>(std::clamp(col.b, 0.0, 255.0));

      size_t px_off = 40 + static_cast<size_t>(dib_y) * row_bytes + static_cast<size_t>(x) * 4;
      dib[px_off] = b;
      dib[px_off + 1] = g;
      dib[px_off + 2] = r;
      dib[px_off + 3] = a;
    }
  }
  return dib;
}

} // namespace

int main(int argc, char** argv) {
  std::string out_path = (argc > 1 && argv[1]) ? argv[1] : "clienix.ico";
  const int sizes[] = {16, 32, 48, 64, 128, 256};
  const int count = static_cast<int>(sizeof(sizes) / sizeof(sizes[0]));

  std::vector<std::vector<uint8_t>> images;
  images.reserve(count);
  for (int sz : sizes) images.push_back(build_dib_entry(sz));

  std::ofstream out(out_path, std::ios::binary | std::ios::trunc);
  if (!out) {
    std::cerr << "Failed to write " << out_path << "\n";
    return 1;
  }

  auto put_u16 = [&](uint16_t v) {
    uint8_t b[2] = {static_cast<uint8_t>(v & 0xFF), static_cast<uint8_t>((v >> 8) & 0xFF)};
    out.write(reinterpret_cast<const char*>(b), 2);
  };
  auto put_u32 = [&](uint32_t v) {
    uint8_t b[4] = {
      static_cast<uint8_t>(v & 0xFF),
      static_cast<uint8_t>((v >> 8) & 0xFF),
      static_cast<uint8_t>((v >> 16) & 0xFF),
      static_cast<uint8_t>((v >> 24) & 0xFF)
    };
    out.write(reinterpret_cast<const char*>(b), 4);
  };

  put_u16(0); // reserved
  put_u16(1); // ICO type
  put_u16(static_cast<uint16_t>(count));

  uint32_t offset = 6u + static_cast<uint32_t>(count) * 16u;
  for (int i = 0; i < count; ++i) {
    uint8_t w = (sizes[i] >= 256) ? 0 : static_cast<uint8_t>(sizes[i]);
    uint8_t h = w;
    out.put(static_cast<char>(w));
    out.put(static_cast<char>(h));
    out.put(0); // palette
    out.put(0); // reserved
    put_u16(1); // planes
    put_u16(32); // bpp
    put_u32(static_cast<uint32_t>(images[i].size()));
    put_u32(offset);
    offset += static_cast<uint32_t>(images[i].size());
  }

  for (const auto& img : images) {
    out.write(reinterpret_cast<const char*>(img.data()), static_cast<std::streamsize>(img.size()));
  }
  return 0;
}
