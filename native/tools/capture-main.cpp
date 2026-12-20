#include "src/MainScreen.hpp"

#include <vellum/canvas/skia_canvas.hpp>
#include <include/core/SkCanvas.h>
#include <include/core/SkData.h>
#include <include/core/SkSurface.h>
#include <include/encode/SkPngEncoder.h>

#include <fstream>
#include <iostream>

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "Usage: tone3000-capture-main <main-empty.png>\n";
    return 2;
  }

  t3k::MainScreen root([](std::size_t) {}, [] {}, [] {});
  root.addKnob("Input", 54).set_value(.5f);
  root.addKnob("Gate", 185).set_value(.2f);
  root.addKnob("Bass", 345).set_value(.5f);
  root.addKnob("Middle", 417).set_value(.5f);
  root.addKnob("Treble", 489).set_value(.5f);
  root.addKnob("Output", 970).set_value(.5f);
  root.set_bounds({0, 0, t3k::MainScreen::designWidth, t3k::MainScreen::designHeight});
  // The upstream main-empty fixture has live-looking meter levels.
  root.setMeterPeaks(.105f, .208f, 0);
  root.layout_children();

  auto surface = SkSurfaces::Raster(SkImageInfo::MakeN32Premul(
      2 * t3k::MainScreen::designWidth, 2 * t3k::MainScreen::designHeight));
  if (!surface) return 1;
  auto* pixels = surface->getCanvas();
  pixels->scale(2, 2);
  vellum::canvas::SkiaCanvas canvas(pixels);
  root.paint_all(canvas);
  SkPixmap image;
  if (!surface->peekPixels(&image)) return 1;
  const auto png = SkPngEncoder::Encode(image, {});
  if (!png) return 1;
  std::ofstream output(argv[1], std::ios::binary);
  output.write(static_cast<const char*>(png->data()), static_cast<std::streamsize>(png->size()));
  return output ? 0 : 1;
}
