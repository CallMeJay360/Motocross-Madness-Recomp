#include "native/title_logo.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <random>

namespace moto::native {
namespace {

// The textures, by the hash of their guest memory.
constexpr uint64_t kTitleMotocross = 0x8d03fbf6776ff6c0;  // 2048x256
constexpr uint64_t kMenuLogo = 0x9d76e8bdff241b69;        // 512x256
constexpr uint64_t kFameStarWords = 0xb8367852421de8cd;   // 512x64
constexpr uint64_t kFameStar = 0xf2b1301fe99a47e6;        // 128x128

constexpr float kRise = 0.035f;  // of the banners, per pixel to the right
constexpr float kSlant = 0.22f;  // of the letters, as in MADNESS

struct Color {
  float r, g, b;
};
constexpr Color kRed = {246, 2, 44};
constexpr Color kLetter = {12, 8, 12};

struct Image {
  int width, height;
  std::vector<uint8_t>& rgba;

  void Blend(int x, int y, Color color, float alpha) {
    if (x < 0 || y < 0 || x >= width || y >= height || alpha <= 0) return;
    alpha = std::min(alpha, 1.0f);
    uint8_t* p = &rgba[(size_t(y) * width + x) * 4];
    const float under = p[3] / 255.0f * (1 - alpha);
    const float total = alpha + under;
    const float parts[3] = {color.r, color.g, color.b};
    for (int i = 0; i < 3; ++i) p[i] = uint8_t((parts[i] * alpha + p[i] * under) / total + 0.5f);
    p[3] = uint8_t(total * 255 + 0.5f);
  }
};

// DXT4/5 to RGBA.
void Decode(const uint8_t* blocks, uint32_t row_pitch, int width, int height,
            std::vector<uint8_t>& rgba) {
  rgba.assign(size_t(width) * height * 4, 0);
  for (int by = 0; by < height / 4; ++by) {
    for (int bx = 0; bx < width / 4; ++bx) {
      const uint8_t* block = blocks + size_t(by) * row_pitch + size_t(bx) * 16;
      int alpha[8] = {block[0], block[1], 0, 0, 0, 0, 0, 255};
      const int steps = alpha[0] > alpha[1] ? 7 : 5;
      for (int i = 1; i < steps; ++i) {
        alpha[i + 1] = ((steps - i) * alpha[0] + i * alpha[1]) / steps;
      }
      uint64_t alpha_bits = 0;
      for (int i = 0; i < 6; ++i) alpha_bits |= uint64_t(block[2 + i]) << (8 * i);
      int color[4][3];
      for (int c = 0; c < 2; ++c) {
        const int packed = block[8 + c * 2] | block[9 + c * 2] << 8;
        color[c][0] = (packed >> 11) * 255 / 31;
        color[c][1] = (packed >> 5 & 63) * 255 / 63;
        color[c][2] = (packed & 31) * 255 / 31;
      }
      for (int i = 0; i < 3; ++i) {
        color[2][i] = (2 * color[0][i] + color[1][i]) / 3;
        color[3][i] = (color[0][i] + 2 * color[1][i]) / 3;
      }
      for (int k = 0; k < 16; ++k) {
        uint8_t* p = &rgba[(size_t(by * 4 + k / 4) * width + bx * 4 + k % 4) * 4];
        const int* rgb = color[block[12 + k / 4] >> (2 * (k % 4)) & 3];
        for (int i = 0; i < 3; ++i) p[i] = uint8_t(rgb[i]);
        p[3] = uint8_t(alpha[alpha_bits >> (3 * k) & 7]);
      }
    }
  }
}

// A letter's coverage.
struct Glyph {
  int width = 0, height = 0;
  std::vector<float> cover;

  float At(int x, int y) const {
    return x >= 0 && y >= 0 && x < width && y < height ? cover[size_t(y) * width + x] : 0;
  }
  float Sample(float x, float y) const {
    const int xi = int(std::floor(x)), yi = int(std::floor(y));
    const float fx = x - xi, fy = y - yi;
    return (At(xi, yi) * (1 - fx) + At(xi + 1, yi) * fx) * (1 - fy) +
           (At(xi, yi + 1) * (1 - fx) + At(xi + 1, yi + 1) * fx) * fy;
  }
};

std::mutex g_lock;
std::vector<Glyph> g_word;  // R E C O M P, once the title's letters were seen

// A white letter of the title's MOTOCROSS.
Glyph Cut(const std::vector<uint8_t>& rgba, int left, int top, int right, int bottom) {
  Glyph glyph{right - left, bottom - top, {}};
  for (int y = top; y < bottom; ++y) {
    for (int x = left; x < right; ++x) {
      const uint8_t* p = &rgba[(size_t(y) * 2048 + x) * 4];
      const float white = (std::min({p[0], p[1], p[2]}) - 70) / 140.0f;
      glyph.cover.push_back(std::clamp(white, 0.0f, 1.0f) * (p[3] / 255.0f));
    }
  }
  return glyph;
}

void CutLetters(const std::vector<uint8_t>& rgba) {
  const Glyph m = Cut(rgba, 141, 82, 370, 241), o = Cut(rgba, 780, 54, 984, 214);
  const Glyph c = Cut(rgba, 1008, 46, 1160, 205), r = Cut(rgba, 1190, 42, 1350, 195);

  // P is the R without its leg.
  Glyph p = r;
  for (int y = int(r.height * 0.68f); y < r.height; ++y) {
    for (int x = int(r.width * 0.40f); x < r.width; ++x) p.cover[size_t(y) * r.width + x] = 0;
  }

  // There is no E: three bars on the R's upright.
  int start = 0;
  while (start < r.width && r.At(start, int(r.height * 0.85f)) <= 0.5f) ++start;
  int upright = start;
  while (upright < r.width && r.At(upright, int(r.height * 0.85f)) > 0.5f) ++upright;
  Glyph e{int(r.width * 0.86f), r.height, {}};
  const int bar = int(r.height * 0.215f);
  for (int y = 0; y < e.height; ++y) {
    for (int x = 0; x < e.width; ++x) {
      float cover = 0;
      if (x < upright) {
        cover = r.At(x, y);
      } else if (y < bar || y >= e.height - bar) {
        cover = 1;
      } else if (std::abs(y - e.height * 0.48f) < bar * 0.48f && x < e.width * 0.92f) {
        cover = 1;
      }
      e.cover.push_back(cover);
    }
  }
  g_word = {r, e, c, o, m, p};
}

// A torn red banner over a splash of ink, leaning like the letters and rising to the right.
void DrawBanner(Image& image, float left, float right, float top, float bottom, float scale) {
  std::minstd_rand random(11);
  const auto between = [&](float a, float b) {
    return a + (b - a) * float(random() - random.min()) / float(random.max() - random.min());
  };
  const float height = bottom - top;
  const Color ink = {14, 14, 20};
  for (const bool is_ink : {true, false}) {
    const float grow = is_ink ? 9 * scale : 0;
    const float tear = (is_ink ? 8 : 4) * scale;
    const int step = int(9 * scale) + 2;
    std::vector<float> upper, lower;
    for (int i = 0; i < int(right - left + height) / step + 6; ++i) {
      upper.push_back(between(-tear, tear));
      lower.push_back(between(-tear, tear));
    }
    const auto torn = [&](const std::vector<float>& points, int i) {
      return points[i / step] + (points[i / step + 1] - points[i / step]) * (i % step) / step;
    };
    for (int x = int(left - grow); x < int(right + grow + height * kSlant) + 1; ++x) {
      const int i = std::max(0, int(x - left + grow));
      const float t = top - kRise * (x - left) - grow + torn(upper, i);
      const float b = bottom - kRise * (x - left) + grow + torn(lower, i);
      for (int y = int(t); y <= int(b); ++y) {
        const float lean = kSlant * (bottom - y);
        const float from = left + lean - grow + between(-7, 7) * scale;
        const float to = right + lean + grow + between(-9, 9) * scale;
        if (x >= from && x <= to) {
          image.Blend(x, y, is_ink ? ink : kRed, std::clamp(std::min(y - t, b - y) + 0.5f, 0.0f, 1.0f));
        }
      }
    }
    for (int spot = 0; spot < (is_ink ? 150 : 50); ++spot) {
      const float cx = between(left, right + height * 0.2f);
      const float edge = between(0, 1) < 0.5f ? top - grow - between(0, 16 * scale)
                                              : bottom + grow + between(0, 16 * scale);
      const float cy = edge - kRise * (cx - left);
      const float radius = between(1, 3) * scale;
      for (int y = int(cy - radius - 1); y <= int(cy + radius + 1); ++y) {
        for (int x = int(cx - radius - 1); x <= int(cx + radius + 1); ++x) {
          image.Blend(x, y, is_ink ? ink : kRed, radius - std::hypot(x - cx, y - cy) + 0.5f);
        }
      }
    }
  }
}

float LetterWidth(const Glyph& glyph, float height) {
  return glyph.width * height / glyph.height * 0.92f;
}

float WordWidth(float height, float gap) {
  float width = -gap;
  for (const Glyph& glyph : g_word) width += LetterWidth(glyph, height) + gap;
  return width;
}

// RECOMP, its feet rising with the banner from `foot` at `left`.
void DrawWord(Image& image, float left, float foot, float height, float gap) {
  constexpr int kSamples = 6;  // across and down each pixel
  float x = left;
  for (const Glyph& glyph : g_word) {
    const float width = LetterWidth(glyph, height);
    const float base = foot - kRise * (x + width / 2 - left);
    for (int row = 0; row <= int(height); ++row) {
      const int y = int(base - height) + row;
      for (int ix = int(x) - 2; ix < int(x + width + kSlant * height) + 3; ++ix) {
        float cover = 0;
        for (int i = 0; i < kSamples; ++i) {
          for (int j = 0; j < kSamples; ++j) {
            const float fy = row + (j + 0.5f) / kSamples;
            const float u = ix + (i + 0.5f) / kSamples - x - kSlant * (height - fy);
            cover += glyph.Sample(u * glyph.width / width - 0.5f,
                                  fy * glyph.height / height - 0.5f);
          }
        }
        image.Blend(ix, y, kLetter, cover / (kSamples * kSamples) * 1.1f);
      }
    }
    x += width + gap;
  }
}

}  // namespace

bool MayBeLogoTexture(uint32_t width, uint32_t height) {
  return (width == 2048 && height == 256) || (width == 512 && (height == 256 || height == 64)) ||
         (width == 128 && height == 128);
}

LogoTexture RedrawLogoTexture(uint64_t hash, uint32_t width, uint32_t height,
                              const uint8_t* blocks, uint32_t row_pitch,
                              std::vector<uint8_t>& rgba) {
  if (hash != kTitleMotocross && hash != kMenuLogo && hash != kFameStarWords &&
      hash != kFameStar) {
    return LogoTexture::kUnchanged;
  }
  const std::lock_guard guard(g_lock);
  Image image{int(width), int(height), rgba};
  if (hash == kFameStar) {
    rgba.assign(size_t(width) * height * 4, 0);
    return LogoTexture::kRedrawn;
  }
  if (hash == kTitleMotocross) {
    Decode(blocks, row_pitch, image.width, image.height, rgba);
    CutLetters(rgba);
    return LogoTexture::kUnchanged;
  }
  if (hash == kFameStarWords) {
    if (g_word.empty()) return LogoTexture::kNotYet;
    rgba.assign(size_t(width) * height * 4, 0);
    constexpr float kHeight = 40, kGap = 3;
    const float word = WordWidth(kHeight, kGap);
    const float left = 228 - word / 2 - 5;  // the old words' middle
    DrawBanner(image, left - 8, left + word + 10, 12, 60, 0.55f);
    DrawWord(image, left + 2, 56, kHeight, kGap);
    return LogoTexture::kRedrawn;
  }
  // The menu is always reached through the title screen, which loads the letters.
  if (g_word.empty()) return LogoTexture::kUnchanged;
  Decode(blocks, row_pitch, image.width, image.height, rgba);
  constexpr float kHeight = 26, kGap = 2;
  const float word = WordWidth(kHeight, kGap);
  const float left = 462 - word;  // ends under MADNESS's right end
  DrawBanner(image, left - 6, left + word + 8, 180, 213, 0.45f);
  DrawWord(image, left + 1, 210, kHeight, kGap);
  return LogoTexture::kRedrawn;
}

}  // namespace moto::native
