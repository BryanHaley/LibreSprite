// LibreSprite
// Copyright (C) 2026  LibreSprite contributors
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "app/app.h"
#include "app/color.h"
#include "app/commands/command.h"
#include "app/console.h"
#include "app/context.h"
#include "app/document.h"
#include "app/file_selector.h"
#include "app/ini_file.h"
#include "app/modules/gui.h"
#include "app/ui/color_button.h"
#include "app/ui/status_bar.h"
#include "app/util/isometric.h"
#include "base/log.h"
#include "base/path.h"
#include "doc/cel.h"
#include "doc/context_observer.h"
#include "doc/document_observer.h"
#include "doc/documents_observer.h"
#include "doc/image.h"
#include "doc/layer.h"
#include "doc/palette.h"
#include "doc/primitives.h"
#include "doc/site.h"
#include "doc/sprite.h"
#include "ui/ui.h"

#include "isometric_preview.xml.h"

#include <memory>

namespace app {

using namespace doc;

namespace {

const char* kSection = "IsometricPreview";

doc::color_t to_color_t(const app::Color& c)
{
  return doc::rgba(c.getRed(), c.getGreen(), c.getBlue(), 255);
}

app::Color to_app_color(doc::color_t c)
{
  return app::Color::fromRgb(doc::rgba_getr(c), doc::rgba_getg(c), doc::rgba_getb(c));
}

// Shows a render scaled up by the largest integer that fits.
class IsoView : public ui::Widget {
public:
  void setImage(const ImageRef& image) {
    m_image = image;
    invalidate();
  }

private:
  void onSizeHint(ui::SizeHintEvent& ev) override {
    ev.setSizeHint(160 * ui::guiscale(), 160 * ui::guiscale());
  }

  void onPaint(ui::PaintEvent& ev) override {
    ui::Graphics* g = ev.graphics();
    const gfx::Rect rc = clientBounds();

    const int cell = 8 * ui::guiscale();
    for (int y=0; y<rc.h; y+=cell)
      for (int x=0; x<rc.w; x+=cell)
        g->fillRect(((x / cell + y / cell) & 1) ? gfx::rgba(128, 128, 128): gfx::rgba(192, 192, 192),
                    gfx::Rect(x, y, cell, cell).createIntersection(rc));

    if (!m_image || m_image->width() <= 0 || m_image->height() <= 0)
      return;

    const Image* img = m_image.get();
    const int scale = std::max(1, std::min(rc.w / img->width(), rc.h / img->height()));
    const int x0 = (rc.w - img->width() * scale) / 2;
    const int y0 = (rc.h - img->height() * scale) / 2;
    for (int y=0; y<img->height(); ++y) {
      int x = 0;
      while (x < img->width()) {
        const color_t c = get_pixel(img, x, y);
        int run = 1;
        while (x + run < img->width() && get_pixel(img, x + run, y) == c)
          ++run;
        if (rgba_geta(c))
          g->fillRect(gfx::rgba(rgba_getr(c), rgba_getg(c), rgba_getb(c)),
                      gfx::Rect(x0 + x * scale, y0 + y * scale, run * scale, scale));
        x += run;
      }
    }
  }

  ImageRef m_image;
};

} // anonymous namespace

class IsometricPreviewWindow : public app::gen::IsometricPreview,
                               public doc::ContextObserver,
                               public doc::DocumentsObserver,
                               public doc::DocumentObserver {
public:
  IsometricPreviewWindow(Context* ctx)
    : m_ctx(ctx)
    , m_rebuildTimer(100, this)
    , m_playTimer(100, this) {
    m_view = new IsoView;
    m_view->setExpansive(true);
    previewBox()->addChild(m_view);

    renderMode()->addItem("Normals");
    renderMode()->addItem("Colored");
    renderMode()->addItem("Textured");
    outline()->addItem("Off");
    outline()->addItem("Outer");
    outline()->addItem("Outer + Inner");
    shading()->addItem("Off");
    shading()->addItem("Interpolate");
    shading()->addItem("Dither");
    shading()->addItem("Sort");

    loadOptions();
    fillShadingOptions();

    rotation()->Change.connect([this]{ onOptionsChange(); });
    slope()->Click.connect([this](ui::Event&){ onOptionsChange(); });
    renderMode()->Change.connect([this]{ onOptionsChange(); });
    outline()->Change.connect([this]{ onOptionsChange(); });
    shading()->Change.connect([this]{
      fillShadingOptions();
      onOptionsChange();
    });
    shadingOption()->Change.connect([this]{ onOptionsChange(); });
    for (ColorButton* button : colorButtons())
      button->Change.connect([this](const app::Color&){ onOptionsChange(); });

    play()->Click.connect([this](ui::Event&){ onPlayChange(); });
    renderSprite()->Click.connect([this](ui::Event&){ onRenderSprite(); });
    exportObj()->Click.connect([this](ui::Event&){ onExportObj(); });

    m_rebuildTimer.Tick.connect([this]{
      // A brush stroke changes the cel image in steps. Wait until it ends.
      if (ui::Manager::getDefault()->getCapture())
        return;
      m_rebuildTimer.stop();
      rebuild();
    });
    m_playTimer.Tick.connect([this]{ onPlayTick(); });

    onOptionsChange();
  }

private:
  bool onProcessMessage(ui::Message* msg) override {
    switch (msg->type()) {
      case ui::kOpenMessage:
        load_window_pos(this, kSection);
        m_ctx->addObserver(this);
        m_ctx->documents().addObserver(this);
        m_frame = m_ctx->activeSite().frame();
        attachDocument(m_ctx->activeDocument());
        break;

      case ui::kCloseMessage:
        save_window_pos(this, kSection);
        saveOptions();
        m_playTimer.stop();
        m_rebuildTimer.stop();
        play()->setSelected(false);
        attachDocument(nullptr);
        m_ctx->documents().removeObserver(this);
        m_ctx->removeObserver(this);
        break;
    }
    return app::gen::IsometricPreview::onProcessMessage(msg);
  }

  std::vector<ColorButton*> colorButtons() {
    return { faceTop(), faceLeft(), faceRight(), outlineColor(),
             shadeLight(), shadeMid(), shadeDark() };
  }

  void loadOptions() {
    iso::Options def;
    rotation()->setValue(get_config_int(kSection, "Rotation", def.rotation));
    slope()->setSelected(get_config_bool(kSection, "Slope", false));
    renderMode()->setSelectedItemIndex(get_config_int(kSection, "RenderMode", 0));
    outline()->setSelectedItemIndex(get_config_int(kSection, "Outline", 0));
    shading()->setSelectedItemIndex(get_config_int(kSection, "Shading", 0));
    m_shadingOption = get_config_int(kSection, "ShadingOption", 0);

    const doc::color_t defaults[] = {
      def.faceColors[0], def.faceColors[1], def.faceColors[2], def.outlineColor,
      def.shadeColors[0], def.shadeColors[1], def.shadeColors[2] };
    int i = 0;
    for (ColorButton* button : colorButtons()) {
      const std::string key = "Color" + std::to_string(i);
      button->setColor(get_config_color(kSection, key.c_str(), to_app_color(defaults[i])));
      ++i;
    }
  }

  void saveOptions() {
    set_config_int(kSection, "Rotation", rotation()->getValue());
    set_config_bool(kSection, "Slope", slope()->isSelected());
    set_config_int(kSection, "RenderMode", renderMode()->getSelectedItemIndex());
    set_config_int(kSection, "Outline", outline()->getSelectedItemIndex());
    set_config_int(kSection, "Shading", shading()->getSelectedItemIndex());
    set_config_int(kSection, "ShadingOption", shadingOption()->getSelectedItemIndex());
    int i = 0;
    for (ColorButton* button : colorButtons()) {
      const std::string key = "Color" + std::to_string(i);
      set_config_color(kSection, key.c_str(), button->getColor());
      ++i;
    }
  }

  // The second shading list depends on the shading kind.
  void fillShadingOptions() {
    const int old = (shadingOption()->getItemCount() > 0 ?
                     shadingOption()->getSelectedItemIndex(): m_shadingOption);
    const int kind = shading()->getSelectedItemIndex();
    if (kind == m_shadingKind)
      return;
    m_shadingKind = kind;

    shadingOption()->removeAllItems();
    switch (iso::Shading(kind)) {
      case iso::Shading::Interpolate:
        shadingOption()->addItem("RGB");
        shadingOption()->addItem("CIELAB");
        break;
      case iso::Shading::Dither:
        shadingOption()->addItem("2x2");
        shadingOption()->addItem("4x4");
        break;
      case iso::Shading::Sort:
        for (const auto& order : iso::sort_orders())
          shadingOption()->addItem(order);
        break;
      default:
        shadingOption()->addItem("-");
        break;
    }
    const int count = shadingOption()->getItemCount();
    shadingOption()->setSelectedItemIndex(old >= 0 && old < count ? old: 0);
  }

  iso::Options options() {
    iso::Options opts;
    opts.rotation = rotation()->getValue();
    opts.slope = slope()->isSelected();
    opts.mode = iso::RenderMode(std::max(0, renderMode()->getSelectedItemIndex()));
    opts.outline = iso::Outline(std::max(0, outline()->getSelectedItemIndex()));
    opts.shading = iso::Shading(std::max(0, shading()->getSelectedItemIndex()));
    opts.shadingOption = std::max(0, shadingOption()->getSelectedItemIndex());
    opts.faceColors[0] = to_color_t(faceTop()->getColor());
    opts.faceColors[1] = to_color_t(faceLeft()->getColor());
    opts.faceColors[2] = to_color_t(faceRight()->getColor());
    opts.outlineColor = to_color_t(outlineColor()->getColor());
    opts.shadeColors[0] = to_color_t(shadeLight()->getColor());
    opts.shadeColors[1] = to_color_t(shadeMid()->getColor());
    opts.shadeColors[2] = to_color_t(shadeDark()->getColor());
    return opts;
  }

  void onOptionsChange() {
    const bool colored = (renderMode()->getSelectedItemIndex() == int(iso::RenderMode::Colored));
    const bool normals = (renderMode()->getSelectedItemIndex() == int(iso::RenderMode::Normals));
    const bool shaded = (shading()->getSelectedItemIndex() != int(iso::Shading::None));
    faceTop()->setEnabled(colored);
    faceLeft()->setEnabled(colored);
    faceRight()->setEnabled(colored);
    outlineColor()->setEnabled(outline()->getSelectedItemIndex() != int(iso::Outline::None));
    shading()->setEnabled(!normals);
    shadingOption()->setEnabled(!normals && shaded);
    shadeLight()->setEnabled(!normals && shaded);
    shadeMid()->setEnabled(!normals && shaded);
    shadeDark()->setEnabled(!normals && shaded);
    redraw();
  }

  void attachDocument(app::Document* document) {
    if (m_document == document)
      return;
    if (m_document)
      m_document->removeObserver(this);
    m_document = document;
    if (m_document)
      m_document->addObserver(this);
    rebuild();
  }

  void rebuild() {
    if (m_document) {
      const Sprite* sprite = m_document->sprite();
      m_frame = std::min(std::max(m_frame, frame_t(0)), sprite->lastFrame());
      m_model.build(sprite, m_frame);
    }
    else
      m_model = iso::Model();
    redraw();
  }

  void redraw() {
    const iso::Options opts = options();
    const gfx::Rect bounds = m_model.screenBounds(opts.rotation);
    if (bounds.isEmpty()) {
      m_view->setImage(nullptr);
      return;
    }
    ImageRef image(Image::create(IMAGE_RGB, bounds.w, bounds.h));
    m_model.render(opts, image.get(), bounds);
    m_view->setImage(image);
  }

  void scheduleRebuild() {
    m_rebuildTimer.start();
  }

  void onPlayChange() {
    if (play()->isSelected() && m_document)
      onPlayTick();
    else
      m_playTimer.stop();
  }

  void onPlayTick() {
    if (!m_document) {
      m_playTimer.stop();
      return;
    }
    const Sprite* sprite = m_document->sprite();
    m_frame = (m_frame + 1) % sprite->totalFrames();
    rebuild();
    m_playTimer.setInterval(std::max(1, sprite->frameDuration(m_frame)));
    m_playTimer.start();
  }

  void onRenderSprite() {
    if (!m_document)
      return;

    const Sprite* sprite = m_document->sprite();
    const iso::Options opts = options();
    const frame_t frames = sprite->totalFrames();

    // All frames share one canvas, so the model stays in place.
    gfx::Rect bounds;
    iso::Model model;
    for (frame_t f=0; f<frames; ++f) {
      model.build(sprite, f);
      bounds |= model.screenBounds(opts.rotation);
    }
    if (bounds.isEmpty()) {
      StatusBar::instance()->setStatusText(2000, "Nothing to render");
      return;
    }

    const Palette* palette = sprite->palette(frame_t(0));
    std::unique_ptr<Sprite> dstSprite(
      Sprite::createBasicSprite(IMAGE_RGB, bounds.w, bounds.h, palette->size()));
    palette->copyColorsTo(*dstSprite->palette(frame_t(0)));
    dstSprite->setTotalFrames(frames);

    LayerImage* layer = static_cast<LayerImage*>(dstSprite->folder()->getFirstLayer());
    for (frame_t f=0; f<frames; ++f) {
      model.build(sprite, f);
      ImageRef image(Image::create(IMAGE_RGB, bounds.w, bounds.h));
      model.render(opts, image.get(), bounds);
      if (f == 0)
        copy_image(layer->cel(f)->image(), image.get());
      else
        layer->addCel(std::make_shared<Cel>(f, image));
      dstSprite->setFrameDuration(f, sprite->frameDuration(f));
    }

    std::unique_ptr<app::Document> dstDoc(new app::Document(dstSprite.release()));
    dstDoc->setFilename(base::get_file_title(m_document->filename()) + "-isometric");
    // Keep showing the source sprite when the new one becomes active.
    m_rendered = dstDoc.get();
    dstDoc->setContext(m_ctx);
    dstDoc.release();
  }

  void onExportObj() {
    if (!m_document || m_model.empty())
      return;

    const std::string filename = app::show_file_selector(
      "Export .obj",
      base::replace_extension(m_document->filename(), "obj"),
      "obj", FileSelectorType::Save);
    if (filename.empty())
      return;

    if (!m_model.exportObj(filename, options()))
      ui::Alert::show("Error<<Could not save \"%s\"||&OK", filename.c_str());
  }

  // ContextObserver
  void onActiveSiteChange(const doc::Site& site) override {
    app::Document* doc = static_cast<app::Document*>(
      const_cast<doc::Document*>(site.document()));
    if (doc && doc == m_rendered)
      return;

    if (doc != m_document) {
      m_frame = site.frame();
      attachDocument(doc);
    }
    else if (site.frame() != m_frame && !play()->isSelected()) {
      m_frame = site.frame();
      rebuild();
    }
  }

  // DocumentsObserver
  void onRemoveDocument(doc::Document* doc) override {
    if (doc == m_rendered)
      m_rendered = nullptr;
    if (doc == m_document)
      attachDocument(nullptr);
  }

  // DocumentObserver
  void onGeneralUpdate(DocumentEvent&) override { scheduleRebuild(); }
  void onAddLayer(DocumentEvent&) override { scheduleRebuild(); }
  void onAfterRemoveLayer(DocumentEvent&) override { scheduleRebuild(); }
  void onAddCel(DocumentEvent&) override { scheduleRebuild(); }
  void onRemoveCel(DocumentEvent&) override { scheduleRebuild(); }
  void onLayerRestacked(DocumentEvent&) override { scheduleRebuild(); }
  void onLayerMergedDown(DocumentEvent&) override { scheduleRebuild(); }
  void onCelPositionChanged(DocumentEvent&) override { scheduleRebuild(); }
  void onSpriteSizeChanged(DocumentEvent&) override { scheduleRebuild(); }
  void onImagePixelsModified(DocumentEvent&) override { scheduleRebuild(); }
  void onSpritePixelsModified(DocumentEvent&) override { scheduleRebuild(); }
  void onExposeSpritePixels(DocumentEvent&) override { scheduleRebuild(); }
  void onTotalFramesChanged(DocumentEvent&) override { scheduleRebuild(); }

  Context* m_ctx;
  app::Document* m_document = nullptr;
  app::Document* m_rendered = nullptr;
  frame_t m_frame = 0;
  int m_shadingKind = -1;
  int m_shadingOption = 0;
  iso::Model m_model;
  IsoView* m_view;
  ui::Timer m_rebuildTimer;
  ui::Timer m_playTimer;
};

class IsometricPreviewCommand : public Command {
public:
  IsometricPreviewCommand();
  Command* clone() const override { return new IsometricPreviewCommand(*this); }

protected:
  void onExecute(Context* ctx) override;
};

static IsometricPreviewWindow* g_window = nullptr;

IsometricPreviewCommand::IsometricPreviewCommand()
  : Command("IsometricPreview",
            "Isometric Preview",
            CmdUIOnlyFlag)
{
}

void IsometricPreviewCommand::onExecute(Context* ctx)
{
  if (!App::instance()->isGui()) {
    LOG("IsometricPreview: not available in headless mode\n");
    Console console(ctx);
    console.printf("IsometricPreview: not available in headless mode\n");
    return;
  }

  if (!g_window)
    g_window = new IsometricPreviewWindow(ctx);

  if (g_window->isVisible())
    g_window->closeWindow(nullptr);
  else
    g_window->openWindow();
}

Command* CommandFactory::createIsometricPreviewCommand()
{
  return new IsometricPreviewCommand;
}

} // namespace app
