// LibreSprite
// Copyright (C) 2026  LibreSprite contributors
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#pragma once

#include "doc/color.h"
#include "doc/frame.h"
#include "doc/image_ref.h"
#include "gfx/rect.h"

#include <cstdint>
#include <string>
#include <vector>

namespace doc {
  class Image;
  class Sprite;
}

namespace app {
namespace iso {

  enum class RenderMode { Normals, Colored, Textured };
  enum class Outline { None, Outer, Inner };
  enum class Shading { None, Interpolate, Dither, Sort };

  struct Options {
    int rotation = 45;
    bool slope = false;
    RenderMode mode = RenderMode::Normals;
    doc::color_t faceColors[3];   // top, left, right
    Outline outline = Outline::None;
    doc::color_t outlineColor;
    Shading shading = Shading::None;
    // Interpolate: 0=RGB, 1=CIELAB. Dither: 0=2x2, 1=4x4.
    // Sort: index in sort_orders().
    int shadingOption = 0;
    doc::color_t shadeColors[3];  // light, mid, dark

    Options();
  };

  // Names for the Sort option, e.g. "TLR" gives the light color to
  // the top faces, mid to the left and dark to the right.
  const std::vector<std::string>& sort_orders();

  // A voxel model made from three views drawn in the sprite:
  //   top-left = top view, bottom-left = front view,
  //   bottom-right = right side view, top-right = not used.
  // Each visible layer makes its own shape. A view that is empty in a
  // layer does not limit that layer's shape.
  class Model {
  public:
    void build(const doc::Sprite* sprite, doc::frame_t frame);
    bool empty() const { return m_count == 0; }

    // Bounds of the render in screen pixels, relative to the center
    // of the voxel grid. Includes one pixel of margin for outlines.
    gfx::Rect screenBounds(int rotation) const;

    // Renders into an RGBA image. "bounds" is the screen area that
    // dst covers (usually screenBounds()).
    void render(const Options& opts, doc::Image* dst,
                const gfx::Rect& bounds) const;

    bool exportObj(const std::string& filename, const Options& opts) const;

  private:
    enum View { Front, Side, Top };

    int index(int x, int y, int z) const {
      return (y * m_d + z) * m_w + x;
    }
    int layerAt(int x, int y, int z) const;
    doc::color_t viewPixel(int layer, View view, int u, int v) const;
    doc::color_t texel(int layer, int x, int y, int z, int axis) const;
    void smoothNormal(int x, int y, int z, double n[3]) const;
    doc::color_t shadeFace(const Options& opts, int layer,
                           int x, int y, int z, int axis, int sign,
                           int px, int py) const;

    int m_w = 0, m_h = 0, m_d = 0;  // x (width), y (up), z (depth)
    int m_spriteW = 0, m_spriteH = 0;
    int m_count = 0;
    int m_min[3] = { 0, 0, 0 };
    int m_max[3] = { 0, 0, 0 };     // exclusive
    std::vector<uint16_t> m_voxels; // 0 = empty, else layer + 1
    std::vector<doc::ImageRef> m_layers;
  };

} // namespace iso
} // namespace app
