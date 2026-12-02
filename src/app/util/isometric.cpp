// LibreSprite
// Copyright (C) 2026  LibreSprite contributors
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "app/util/isometric.h"

#include "base/fstream_path.h"
#include "doc/image.h"
#include "doc/image_impl.h"
#include "doc/layer.h"
#include "doc/primitives.h"
#include "doc/primitives_fast.h"
#include "doc/sprite.h"
#include "render/render.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>

namespace app {
namespace iso {

using namespace doc;

namespace {

const double kPi = 3.14159265358979323846;
const double kSqrt2 = 1.4142135623730951;
const double kInf = std::numeric_limits<double>::infinity();
const int kMaxSize = 256;

// The camera looks along (0, -1/sqrt(2), 1) in the rotated frame
// (a, y, b). These are its up and "toward camera" vectors.
const double kUpY = 0.816496580927726;
const double kUpB = 0.5773502691896258;
const double kToY = 0.5773502691896258;
const double kToB = -0.816496580927726;

enum Face { kTop, kLeft, kRight };

struct Hit {
  int layer = 0;  // 0 = no hit, else layer + 1
  int v[3];
  int axis;
  int sign;
  double depth;
};

double clamp01(double v) { return std::min(1.0, std::max(0.0, v)); }

color_t multiply(color_t a, color_t b)
{
  return rgba(rgba_getr(a) * rgba_getr(b) / 255,
              rgba_getg(a) * rgba_getg(b) / 255,
              rgba_getb(a) * rgba_getb(b) / 255, 255);
}

color_t lerp_rgb(color_t a, color_t b, double t)
{
  return rgba(int(rgba_getr(a) + (rgba_getr(b) - rgba_getr(a)) * t + 0.5),
              int(rgba_getg(a) + (rgba_getg(b) - rgba_getg(a)) * t + 0.5),
              int(rgba_getb(a) + (rgba_getb(b) - rgba_getb(a)) * t + 0.5), 255);
}

double to_linear(int c)
{
  double v = c / 255.0;
  return (v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4));
}

int to_srgb(double v)
{
  v = (v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1 / 2.4) - 0.055);
  return int(clamp01(v) * 255 + 0.5);
}

double lab_f(double t)
{
  return (t > 0.008856 ? std::cbrt(t) : 7.787 * t + 16.0 / 116.0);
}

double lab_finv(double f)
{
  double f3 = f * f * f;
  return (f3 > 0.008856 ? f3 : (f - 16.0 / 116.0) / 7.787);
}

void rgb_to_lab(color_t c, double lab[3])
{
  double r = to_linear(rgba_getr(c));
  double g = to_linear(rgba_getg(c));
  double b = to_linear(rgba_getb(c));
  double fx = lab_f((0.4124 * r + 0.3576 * g + 0.1805 * b) / 0.95047);
  double fy = lab_f(0.2126 * r + 0.7152 * g + 0.0722 * b);
  double fz = lab_f((0.0193 * r + 0.1192 * g + 0.9505 * b) / 1.08883);
  lab[0] = 116 * fy - 16;
  lab[1] = 500 * (fx - fy);
  lab[2] = 200 * (fy - fz);
}

color_t lab_to_rgb(const double lab[3])
{
  double fy = (lab[0] + 16) / 116;
  double x = lab_finv(fy + lab[1] / 500) * 0.95047;
  double y = lab_finv(fy);
  double z = lab_finv(fy - lab[2] / 200) * 1.08883;
  return rgba(to_srgb( 3.2406 * x - 1.5372 * y - 0.4986 * z),
              to_srgb(-0.9689 * x + 1.8758 * y + 0.0415 * z),
              to_srgb( 0.0557 * x - 0.2040 * y + 1.0570 * z), 255);
}

color_t lerp_lab(color_t a, color_t b, double t)
{
  double la[3], lb[3];
  rgb_to_lab(a, la);
  rgb_to_lab(b, lb);
  for (int i=0; i<3; ++i)
    la[i] += (lb[i] - la[i]) * t;
  return lab_to_rgb(la);
}

double bayer(int option, int x, int y)
{
  static const int m2[4] = { 0, 2, 3, 1 };
  static const int m4[16] = { 0, 8, 2, 10, 12, 4, 14, 6,
                              3, 11, 1, 9, 15, 7, 13, 5 };
  if (option == 0)
    return (m2[(y & 1) * 2 + (x & 1)] + 0.5) / 4;
  return (m4[(y & 3) * 4 + (x & 3)] + 0.5) / 16;
}

} // anonymous namespace

Options::Options()
{
  faceColors[0] = rgba(255, 164, 49, 255);
  faceColors[1] = rgba(189, 83, 20, 255);
  faceColors[2] = rgba(139, 52, 18, 255);
  outlineColor = rgba(0, 0, 0, 255);
  shadeColors[0] = rgba(255, 255, 255, 255);
  shadeColors[1] = rgba(170, 170, 190, 255);
  shadeColors[2] = rgba(70, 70, 100, 255);
}

const std::vector<std::string>& sort_orders()
{
  static const std::vector<std::string> orders = {
    "TLR", "TRL", "LTR", "LRT", "RTL", "RLT"
  };
  return orders;
}

void Model::build(const Sprite* sprite, frame_t frame)
{
  m_spriteW = sprite->width();
  m_spriteH = sprite->height();
  const int hw = m_spriteW / 2;
  const int hh = m_spriteH / 2;
  m_w = std::min(hw, kMaxSize);
  m_h = std::min(m_spriteH - hh, kMaxSize);
  m_d = std::min(std::min(m_spriteW - hw, hh), kMaxSize);
  m_count = 0;
  m_layers.clear();
  m_voxels.clear();
  if (m_w <= 0 || m_h <= 0 || m_d <= 0)
    return;
  m_voxels.assign(m_w * m_h * m_d, 0);

  std::vector<Layer*> layers;
  sprite->getLayersList(layers);
  render::Render render;

  std::vector<uint8_t> front, side, top;
  for (Layer* layer : layers) {
    if (!layer->isImage() || !layer->isVisible() || layer->isBackground())
      continue;
    if (m_layers.size() >= 0xfffe)
      break;

    ImageRef image(Image::create(IMAGE_RGB, m_spriteW, m_spriteH));
    clear_image(image.get(), 0);
    render.renderLayer(image.get(), layer, frame);
    const int L = int(m_layers.size());
    m_layers.push_back(image);

    // Opaque masks of the three views.
    front.assign(m_w * m_h, 0);
    side.assign(m_d * m_h, 0);
    top.assign(m_w * m_d, 0);
    bool hasFront = false, hasSide = false, hasTop = false;
    for (int y=0; y<m_h; ++y) {
      for (int x=0; x<m_w; ++x)
        if (rgba_geta(viewPixel(L, Front, x, y)) >= 128)
          hasFront = front[y * m_w + x] = 1;
      for (int z=0; z<m_d; ++z)
        if (rgba_geta(viewPixel(L, Side, z, y)) >= 128)
          hasSide = side[y * m_d + z] = 1;
    }
    for (int z=0; z<m_d; ++z)
      for (int x=0; x<m_w; ++x)
        if (rgba_geta(viewPixel(L, Top, x, z)) >= 128)
          hasTop = top[z * m_w + x] = 1;

    if (!hasFront && !hasSide && !hasTop)
      continue;
    if (!hasFront) std::fill(front.begin(), front.end(), 1);
    if (!hasSide) std::fill(side.begin(), side.end(), 1);
    if (!hasTop) std::fill(top.begin(), top.end(), 1);

    for (int y=0; y<m_h; ++y)
      for (int x=0; x<m_w; ++x) {
        if (!front[y * m_w + x])
          continue;
        for (int z=0; z<m_d; ++z)
          if (side[y * m_d + z] && top[z * m_w + x])
            m_voxels[index(x, y, z)] = uint16_t(L + 1);
      }
  }

  for (int i=0; i<3; ++i) {
    m_min[i] = std::numeric_limits<int>::max();
    m_max[i] = 0;
  }
  for (int y=0; y<m_h; ++y)
    for (int z=0; z<m_d; ++z)
      for (int x=0; x<m_w; ++x) {
        if (!m_voxels[index(x, y, z)])
          continue;
        ++m_count;
        const int v[3] = { x, y, z };
        for (int i=0; i<3; ++i) {
          m_min[i] = std::min(m_min[i], v[i]);
          m_max[i] = std::max(m_max[i], v[i] + 1);
        }
      }
}

int Model::layerAt(int x, int y, int z) const
{
  if (x < 0 || y < 0 || z < 0 || x >= m_w || y >= m_h || z >= m_d)
    return 0;
  return m_voxels[index(x, y, z)];
}

color_t Model::viewPixel(int layer, View view, int u, int v) const
{
  const Image* image = m_layers[layer].get();
  int px, py;
  switch (view) {
    case Front:
      px = u;
      py = m_spriteH - 1 - v;
      break;
    case Side:
      // Right side view: the front is at the right edge.
      px = m_spriteW / 2 + (m_d - 1 - u);
      py = m_spriteH - 1 - v;
      break;
    default:
      // Top view: the front is at the bottom edge.
      px = u;
      py = m_spriteH / 2 - 1 - v;
      break;
  }
  return get_pixel_fast<RgbTraits>(image, px, py);
}

color_t Model::texel(int layer, int x, int y, int z, int axis) const
{
  const View preferred = (axis == 0 ? Side: (axis == 1 ? Top: Front));
  for (View view : { preferred, Front, Side, Top }) {
    color_t c;
    switch (view) {
      case Front: c = viewPixel(layer, Front, x, y); break;
      case Side: c = viewPixel(layer, Side, z, y); break;
      default: c = viewPixel(layer, Top, x, z); break;
    }
    if (rgba_geta(c) >= 128)
      return c;
  }
  return rgba(128, 128, 128, 255);
}

void Model::smoothNormal(int x, int y, int z, double n[3]) const
{
  double g[3] = { 0, 0, 0 };
  for (int dz=-2; dz<=2; ++dz)
    for (int dy=-2; dy<=2; ++dy)
      for (int dx=-2; dx<=2; ++dx)
        if (layerAt(x+dx, y+dy, z+dz)) {
          g[0] -= dx;
          g[1] -= dy;
          g[2] -= dz;
        }
  const double len = std::sqrt(g[0]*g[0] + g[1]*g[1] + g[2]*g[2]);
  if (len < 1e-6)
    return;
  for (int i=0; i<3; ++i)
    n[i] = g[i] / len;
}

color_t Model::shadeFace(const Options& opts, int layer,
                         int x, int y, int z, int axis, int sign,
                         int px, int py) const
{
  double n[3] = { 0, 0, 0 };
  n[axis] = sign;
  if (opts.slope)
    smoothNormal(x, y, z, n);

  // Normal in view space: x = right, y = up, z = toward the camera.
  const double rad = opts.rotation * kPi / 180;
  const double c = std::cos(rad), s = std::sin(rad);
  const double na = n[0] * c - n[2] * s;
  const double nb = n[0] * s + n[2] * c;
  const double vx = na;
  const double vy = kUpY * n[1] + kUpB * nb;
  const double vz = kToY * n[1] + kToB * nb;

  if (opts.mode == RenderMode::Normals)
    return rgba(int(clamp01((vx + 1) / 2) * 255 + 0.5),
                int(clamp01((vy + 1) / 2) * 255 + 0.5),
                int(clamp01((vz + 1) / 2) * 255 + 0.5), 255);

  const Face face = (vy > 0.3 ? kTop: (vx < 0 ? kLeft: kRight));
  color_t base;
  if (opts.mode == RenderMode::Colored)
    base = opts.faceColors[face];
  else
    base = texel(layer, x, y, z, axis);

  switch (opts.shading) {
    case Shading::None:
      return rgba(rgba_getr(base), rgba_getg(base), rgba_getb(base), 255);

    case Shading::Sort: {
      const std::string& order = sort_orders()[
        std::min(std::max(opts.shadingOption, 0), int(sort_orders().size()) - 1)];
      const char letter = "TLR"[face];
      return multiply(base, opts.shadeColors[order.find(letter)]);
    }

    case Shading::Interpolate:
    case Shading::Dither: {
      // Light from the top-left, a little toward the camera.
      const double l = clamp01((-0.5 * vx + 0.8 * vy + 0.6 * vz) / 1.118);
      const color_t lo = (l < 0.5 ? opts.shadeColors[2]: opts.shadeColors[1]);
      const color_t hi = (l < 0.5 ? opts.shadeColors[1]: opts.shadeColors[0]);
      const double t = (l < 0.5 ? l * 2: (l - 0.5) * 2);
      color_t shade;
      if (opts.shading == Shading::Dither)
        shade = (t > bayer(opts.shadingOption, px, py) ? hi: lo);
      else if (opts.shadingOption == 1)
        shade = lerp_lab(lo, hi, t);
      else
        shade = lerp_rgb(lo, hi, t);
      return multiply(base, shade);
    }
  }
  return base;
}

gfx::Rect Model::screenBounds(int rotation) const
{
  if (empty())
    return gfx::Rect();

  const double rad = rotation * kPi / 180;
  const double c = std::cos(rad), s = std::sin(rad);
  double x0 = kInf, y0 = kInf, x1 = -kInf, y1 = -kInf;
  for (int i=0; i<8; ++i) {
    const double x = (i & 1 ? m_max[0]: m_min[0]) - m_w / 2.0;
    const double y = (i & 2 ? m_max[1]: m_min[1]) - m_h / 2.0;
    const double z = (i & 4 ? m_max[2]: m_min[2]) - m_d / 2.0;
    const double a = x * c - z * s;
    const double b = x * s + z * c;
    const double sx = kSqrt2 * a;
    const double sy = -y - b / kSqrt2;
    x0 = std::min(x0, sx);
    y0 = std::min(y0, sy);
    x1 = std::max(x1, sx);
    y1 = std::max(y1, sy);
  }
  const int ix0 = int(std::floor(x0)) - 1;
  const int iy0 = int(std::floor(y0)) - 1;
  return gfx::Rect(ix0, iy0,
                   int(std::ceil(x1)) + 1 - ix0,
                   int(std::ceil(y1)) + 1 - iy0);
}

void Model::render(const Options& opts, Image* dst,
                   const gfx::Rect& bounds) const
{
  clear_image(dst, 0);
  if (empty())
    return;

  const int W = dst->width();
  const int H = dst->height();
  const double rad = opts.rotation * kPi / 180;
  const double c = std::cos(rad), s = std::sin(rad);
  const double center[3] = { m_w / 2.0, m_h / 2.0, m_d / 2.0 };
  // Ray direction per unit of depth (b).
  const double D[3] = { s, -1 / kSqrt2, c };

  std::vector<Hit> hits(W * H);

  for (int py=0; py<H; ++py) {
    for (int px=0; px<W; ++px) {
      const double sx = bounds.x + px + 0.5;
      const double sy = bounds.y + py + 0.5;
      const double a = sx / kSqrt2;
      // Point of the ray at depth 0.
      const double O[3] = { c * a + center[0], -sy + center[1], -s * a + center[2] };

      double t0 = -kInf, t1 = kInf;
      int axis = 1;
      bool miss = false;
      for (int i=0; i<3; ++i) {
        if (std::fabs(D[i]) < 1e-12) {
          if (O[i] < m_min[i] || O[i] > m_max[i])
            miss = true;
          continue;
        }
        double ta = (m_min[i] - O[i]) / D[i];
        double tb = (m_max[i] - O[i]) / D[i];
        if (ta > tb)
          std::swap(ta, tb);
        if (ta > t0) {
          t0 = ta;
          axis = i;
        }
        t1 = std::min(t1, tb);
      }
      if (miss || t0 > t1)
        continue;

      int v[3], step[3];
      double tMax[3], tDelta[3];
      for (int i=0; i<3; ++i) {
        const double p = O[i] + D[i] * (t0 + 1e-7);
        v[i] = std::min(std::max(int(std::floor(p)), m_min[i]), m_max[i] - 1);
        if (std::fabs(D[i]) < 1e-12) {
          step[i] = 0;
          tMax[i] = tDelta[i] = kInf;
        }
        else {
          step[i] = (D[i] > 0 ? 1: -1);
          tMax[i] = ((D[i] > 0 ? v[i] + 1: v[i]) - O[i]) / D[i];
          tDelta[i] = 1 / std::fabs(D[i]);
        }
      }

      double t = t0;
      while (true) {
        const int L = layerAt(v[0], v[1], v[2]);
        if (L) {
          Hit& hit = hits[py * W + px];
          hit.layer = L;
          std::copy(v, v+3, hit.v);
          hit.axis = axis;
          hit.sign = (step[axis] > 0 ? -1: 1);
          hit.depth = t;
          put_pixel_fast<RgbTraits>(
            dst, px, py,
            shadeFace(opts, L-1, v[0], v[1], v[2], hit.axis, hit.sign, px, py));
          break;
        }
        int i = (tMax[0] < tMax[1] ? (tMax[0] < tMax[2] ? 0: 2)
                                   : (tMax[1] < tMax[2] ? 1: 2));
        t = tMax[i];
        v[i] += step[i];
        tMax[i] += tDelta[i];
        axis = i;
        if (v[i] < m_min[i] || v[i] >= m_max[i])
          break;
      }
    }
  }

  if (opts.outline == Outline::None)
    return;

  // Two hits belong to one surface when they are on the same face plane
  // or on touching voxels.
  auto sameSurface = [](const Hit& p, const Hit& q) {
    if (p.axis == q.axis && p.sign == q.sign &&
        p.v[p.axis] == q.v[q.axis])
      return true;
    for (int i=0; i<3; ++i)
      if (std::abs(p.v[i] - q.v[i]) > 1)
        return false;
    return true;
  };

  std::vector<int> lines;
  const int dx[4] = { -1, 1, 0, 0 };
  const int dy[4] = { 0, 0, -1, 1 };
  for (int py=0; py<H; ++py) {
    for (int px=0; px<W; ++px) {
      const Hit& p = hits[py * W + px];
      for (int k=0; k<4; ++k) {
        const int qx = px + dx[k];
        const int qy = py + dy[k];
        if (qx < 0 || qy < 0 || qx >= W || qy >= H)
          continue;
        const Hit& q = hits[qy * W + qx];
        if (!q.layer)
          continue;
        // Draw the line on the far side of an edge.
        bool line;
        if (!p.layer)
          line = true;
        else if (opts.outline == Outline::Inner && q.depth < p.depth)
          line = (p.layer != q.layer || !sameSurface(p, q));
        else
          line = false;
        if (line) {
          lines.push_back(py * W + px);
          break;
        }
      }
    }
  }
  for (int i : lines)
    put_pixel_fast<RgbTraits>(dst, i % W, i / W, opts.outlineColor);
}

bool Model::exportObj(const std::string& filename, const Options& opts) const
{
  std::ofstream f(FSTREAM_PATH(filename));
  if (!f)
    return false;

  f << "# Made with LibreSprite\n";
  // Normal index = axis*2 + (sign > 0) + 1. The z axis is flipped so
  // the front faces +Z.
  f << "vn -1 0 0\nvn 1 0 0\nvn 0 -1 0\nvn 0 1 0\nvn 0 0 1\nvn 0 0 -1\n";

  const double cx = m_w / 2.0, cz = m_d / 2.0;
  int nverts = 0;
  for (int y=0; y<m_h; ++y)
    for (int z=0; z<m_d; ++z)
      for (int x=0; x<m_w; ++x) {
        const int L = layerAt(x, y, z);
        if (!L)
          continue;
        const int v[3] = { x, y, z };
        for (int axis=0; axis<3; ++axis)
          for (int sign=-1; sign<=1; sign+=2) {
            int nb[3] = { x, y, z };
            nb[axis] += sign;
            if (layerAt(nb[0], nb[1], nb[2]))
              continue;

            const color_t col = shadeFace(opts, L-1, x, y, z, axis, sign, x, y);
            const int u = (axis + 1) % 3, w = (axis + 2) % 3;
            const int du[4] = { 0, 1, 1, 0 };
            const int dw[4] = { 0, 0, 1, 1 };
            double corners[4][3];
            for (int k=0; k<4; ++k) {
              int p[3];
              p[axis] = v[axis] + (sign > 0 ? 1: 0);
              p[u] = v[u] + du[k];
              p[w] = v[w] + dw[k];
              corners[k][0] = p[0] - cx;
              corners[k][1] = p[1];
              corners[k][2] = cz - p[2];
            }

            double outN[3] = { 0, 0, 0 };
            outN[axis] = (axis == 2 ? -sign: sign);
            double e1[3], e2[3];
            for (int i=0; i<3; ++i) {
              e1[i] = corners[1][i] - corners[0][i];
              e2[i] = corners[2][i] - corners[0][i];
            }
            const double cross[3] = { e1[1]*e2[2] - e1[2]*e2[1],
                                      e1[2]*e2[0] - e1[0]*e2[2],
                                      e1[0]*e2[1] - e1[1]*e2[0] };
            const bool flip = (cross[0]*outN[0] + cross[1]*outN[1] + cross[2]*outN[2] < 0);

            for (int k=0; k<4; ++k)
              f << "v " << corners[k][0] << ' ' << corners[k][1] << ' ' << corners[k][2] << ' '
                << rgba_getr(col) / 255.0 << ' '
                << rgba_getg(col) / 255.0 << ' '
                << rgba_getb(col) / 255.0 << '\n';

            const int ni = axis * 2 + (sign > 0 ? 1: 0) + 1;
            f << 'f';
            for (int k=0; k<4; ++k) {
              const int idx = nverts + 1 + (flip ? 3 - k: k);
              f << ' ' << idx << "//" << ni;
            }
            f << '\n';
            nverts += 4;
          }
      }
  return bool(f);
}

} // namespace iso
} // namespace app
