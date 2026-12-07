#include "Graphics/PathFlattener.hpp"

#include <Lambda/Graphics/Path.hpp>

#include <doctest/doctest.h>

using namespace lambdaui;

TEST_CASE("PathFlattener flattens rounded rect commands without recursion") {
  Path path;
  path.rect(Rect{0.f, 0.f, 24.f, 12.f}, CornerRadius{4.f});

  auto subpaths = PathFlattener::flattenSubpaths(path);

  REQUIRE(subpaths.size() == 1);
  CHECK(subpaths[0].size() > 4);
  CHECK(subpaths[0].size() < 128);
  CHECK(subpaths[0].front() == subpaths[0].back());
}

TEST_CASE("PathFlattener flattens sharp rect commands as one closed contour") {
  Path path;
  path.rect(Rect{2.f, 3.f, 10.f, 8.f});

  auto subpaths = PathFlattener::flattenSubpaths(path);

  REQUIRE(subpaths.size() == 1);
  REQUIRE(subpaths[0].size() == 5);
  CHECK(subpaths[0][0] == Point{2.f, 3.f});
  CHECK(subpaths[0][1] == Point{12.f, 3.f});
  CHECK(subpaths[0][2] == Point{12.f, 11.f});
  CHECK(subpaths[0][3] == Point{2.f, 11.f});
  CHECK(subpaths[0][4] == Point{2.f, 3.f});
}

TEST_CASE("PathFlattener keeps separate contours for multiple circles and ellipses") {
  Path path;
  path.circle(Point{10.f, 10.f}, 5.f);
  path.ellipse(Point{40.f, 10.f}, 8.f, 4.f);

  auto subpaths = PathFlattener::flattenSubpaths(path);

  REQUIRE(subpaths.size() == 2);
  CHECK(subpaths[0].front() == subpaths[0].back());
  CHECK(subpaths[1].front() == subpaths[1].back());
}

TEST_CASE("PathFlattener handles degenerate two-point zero-length stroke safely") {
  std::vector<Point> const degenerate{{10.f, 10.f}, {10.f, 10.f}};
  TessellatedPath mesh =
      PathFlattener::tessellateStroke(degenerate, 2.f, Colors::white, StrokeJoin::Miter, StrokeCap::Butt);
  CHECK(mesh.vertices.empty());
}

TEST_CASE("Path::rect clamps negative corner radii to zero") {
  Path path;
  path.rect(Rect{0.f, 0.f, 20.f, 10.f}, CornerRadius{-5.f, 2.f, -1.f, 100.f});

  REQUIRE(path.commandCount() == 1);
  auto cv = path.command(0);
  REQUIRE(cv.dataCount >= 8);
  CHECK(cv.data[4] == doctest::Approx(0.f));
  CHECK(cv.data[5] == doctest::Approx(2.f));
  CHECK(cv.data[6] == doctest::Approx(0.f));
  CHECK(cv.data[7] == doctest::Approx(5.f));
}
