// A headless TextureOps for the text tests: every upload's pixels are kept in memory instead of GL.
#pragma once

#include <cstddef>
#include <map>
#include <vector>

#include "imgui_accesskit/run_cache.h"

namespace imgui_accesskit::text::test_support {

struct Texture {
  int width = 0, height = 0, channels = 1;
  std::vector<unsigned char> pixels;  // tightly packed rows
};

// Must outlive the RunCache it is given to.
class RecordingTextures {
 public:
  TextureOps ops() {
    TextureOps o;
    o.upload_alpha = [this](const unsigned char* data, int width, int height, int stride, TextureId reuse) {
      const TextureId id = reuse != 0 ? reuse : next_++;
      Texture& t = live_[id];
      t = {width, height, 1, {}};
      for (int y = 0; y < height; ++y) {
        const unsigned char* row = data + static_cast<size_t>(y) * static_cast<size_t>(stride);
        t.pixels.insert(t.pixels.end(), row, row + width);
      }
      ++uploads_;
      last_ = id;
      return id;
    };
    o.upload_rgba = [this](const unsigned char* data, int width, int height) {
      const TextureId id = next_++;
      live_[id] = {width, height, 4, {data, data + static_cast<size_t>(width) * static_cast<size_t>(height) * 4}};
      ++uploads_;
      last_ = id;
      return id;
    };
    o.destroy = [this](TextureId id) {
      destroyed_.push_back(id);
      live_.erase(id);
    };
    return o;
  }

  const Texture* find(TextureId id) const {
    const auto it = live_.find(id);
    return it == live_.end() ? nullptr : &it->second;
  }
  int uploads() const { return uploads_; }
  TextureId last_upload() const { return last_; }
  size_t live() const { return live_.size(); }
  const std::vector<TextureId>& destroyed() const { return destroyed_; }

 private:
  std::map<TextureId, Texture> live_;
  std::vector<TextureId> destroyed_;
  // Start above 32 bits to verify 64-bit texture handles (e.g. D3D11 SRV pointers) never truncate.
  TextureId next_ = 0x100000001ULL, last_ = 0;
  int uploads_ = 0;
};

}  // namespace imgui_accesskit::text::test_support
