#include <Lambda/UI/Views/Grid.hpp>

#include <Lambda/Detail/SmallVector.hpp>
#include <Lambda/SceneGraph/SceneNode.hpp>
#include <Lambda/UI/MeasureContext.hpp>
#include <Lambda/UI/MountContext.hpp>
#include <Lambda/UI/Detail/MountPosition.hpp>

#include "UI/ViewLayout/ContainerScope.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <vector>

namespace lambdaui {

namespace {

constexpr float kGridLayoutEpsilon = 1e-4f;

std::size_t clampedColumns(std::size_t columns) {
  return std::max<std::size_t>(1, columns);
}

std::size_t colSpanFor(Grid const& grid, std::size_t index) {
  if (index < grid.children.size()) {
    return std::max<std::size_t>(1, std::min(grid.children[index].colSpan(),
                                             clampedColumns(grid.columns)));
  }
  return 1;
}

std::size_t rowSpanFor(Grid const& grid, std::size_t index) {
  if (index < grid.children.size()) {
    return std::max<std::size_t>(1, grid.children[index].rowSpan());
  }
  return 1;
}

LayoutConstraints fixedConstraints(Size size) {
  return LayoutConstraints{
      .maxWidth = std::max(0.f, size.width),
      .maxHeight = std::max(0.f, size.height),
      .minWidth = std::max(0.f, size.width),
      .minHeight = std::max(0.f, size.height),
  };
}

Size measureChild(Element const& child, MeasureContext& ctx, LayoutConstraints const& constraints,
                  TextSystem& textSystem) {
  ctx.pushConstraints(constraints, LayoutHints{});
  Size size = child.measure(ctx, constraints, LayoutHints{}, textSystem);
  ctx.popConstraints();
  return size;
}

float alignedOffset(float cellExtent, float childExtent, Alignment alignment) {
  switch (alignment) {
  case Alignment::Start:
  case Alignment::Stretch:
    return 0.f;
  case Alignment::Center:
    return std::max(0.f, (cellExtent - childExtent) * 0.5f);
  case Alignment::End:
    return std::max(0.f, cellExtent - childExtent);
  }
  return 0.f;
}

struct GridPlan {
  Size size{};
  std::vector<Rect> slots;
};

struct MountedGridChild {
  scenegraph::SceneNode* node = nullptr;
  Point layoutOrigin{};
  std::size_t childIndex = 0;
};

struct GridPlacement {
  std::size_t row = 0;
  std::size_t column = 0;
  std::size_t colSpan = 1;
  std::size_t rowSpan = 1;
};

struct OccupancyGrid {
  std::size_t columns = 1;
  std::size_t rows = 0;
  detail::SmallVector<std::uint8_t, 64> cells;

  bool occupied(std::size_t r, std::size_t c) const noexcept {
    return r < rows && cells[r * columns + c] != 0;
  }

  void ensureRows(std::size_t requiredRows) {
    if (requiredRows > rows) {
      std::size_t const target = requiredRows * columns;
      cells.reserve(target);
      while (cells.size() < target) {
        cells.push_back(0);
      }
      rows = requiredRows;
    }
  }

  void set(std::size_t r, std::size_t c) noexcept {
    cells[r * columns + c] = 1;
  }
};

bool canOccupy(OccupancyGrid const& occupied, std::size_t row, std::size_t column,
               std::size_t colSpan, std::size_t rowSpan, std::size_t columns) {
  if (column + colSpan > columns) {
    return false;
  }
  for (std::size_t r = row; r < row + rowSpan; ++r) {
    if (r >= occupied.rows) {
      continue;
    }
    for (std::size_t c = column; c < column + colSpan; ++c) {
      if (occupied.occupied(r, c)) {
        return false;
      }
    }
  }
  return true;
}

void markOccupied(OccupancyGrid& occupied, GridPlacement const& placement, std::size_t /*columns*/) {
  std::size_t const requiredRows = placement.row + placement.rowSpan;
  occupied.ensureRows(requiredRows);
  for (std::size_t r = placement.row; r < placement.row + placement.rowSpan; ++r) {
    for (std::size_t c = placement.column; c < placement.column + placement.colSpan; ++c) {
      occupied.set(r, c);
    }
  }
}

std::vector<GridPlacement> placeGridItems(Grid const& grid, std::size_t count) {
  std::size_t const columns = clampedColumns(grid.columns);
  std::vector<GridPlacement> placements(count);
  OccupancyGrid occupied{.columns = columns};
  std::size_t row = 0;
  std::size_t column = 0;

  for (std::size_t i = 0; i < count; ++i) {
    GridPlacement placement{
        .row = row,
        .column = column,
        .colSpan = colSpanFor(grid, i),
        .rowSpan = rowSpanFor(grid, i),
    };

    while (!canOccupy(occupied, placement.row, placement.column,
                      placement.colSpan, placement.rowSpan, columns)) {
      ++placement.column;
      if (placement.column >= columns) {
        ++placement.row;
        placement.column = 0;
      }
    }

    placements[i] = placement;
    markOccupied(occupied, placement, columns);

    row = placement.row;
    column = placement.column + placement.colSpan;
    if (column >= columns) {
      ++row;
      column = 0;
    }
  }

  return placements;
}

float slotWidth(GridPlacement const& placement, float columnWidth, float horizontalSpacing) {
  return columnWidth * static_cast<float>(placement.colSpan) +
         horizontalSpacing * static_cast<float>(placement.colSpan - 1);
}

float spannedHeight(std::span<float const> rowHeights, std::size_t row,
                    std::size_t rowSpan, float verticalSpacing) {
  float height = 0.f;
  for (std::size_t r = row; r < row + rowSpan && r < rowHeights.size(); ++r) {
    height += rowHeights[r];
  }
  if (rowSpan > 1) {
    height += verticalSpacing * static_cast<float>(rowSpan - 1);
  }
  return height;
}

float totalRowSpacing(std::size_t rows, float verticalSpacing) {
  return rows > 1 ? static_cast<float>(rows - 1) * verticalSpacing : 0.f;
}

float rowHeightSum(std::span<float const> rowHeights) {
  float total = 0.f;
  for (float height : rowHeights) {
    total += height;
  }
  return total;
}

float assignedGridHeight(LayoutConstraints const& constraints) {
  if (std::isfinite(constraints.maxHeight) && constraints.maxHeight > 0.f &&
      constraints.minHeight >= constraints.maxHeight - kGridLayoutEpsilon) {
    return constraints.maxHeight;
  }
  return constraints.minHeight > 0.f ? constraints.minHeight : 0.f;
}

void stretchRowsToAssignedHeight(detail::SmallVector<float, 16>& rowHeights, float verticalSpacing,
                                 LayoutConstraints const& constraints) {
  if (rowHeights.empty()) {
    return;
  }

  float const assignedHeight = assignedGridHeight(constraints);
  if (assignedHeight <= 0.f) {
    return;
  }

  float const targetRowsHeight =
      std::max(0.f, assignedHeight - totalRowSpacing(rowHeights.size(), verticalSpacing));
  float const minimumRowsHeight = rowHeightSum({rowHeights.data(), rowHeights.size()});
  if (targetRowsHeight <= minimumRowsHeight + kGridLayoutEpsilon) {
    return;
  }

  detail::SmallVector<std::uint8_t, 16> locked;
  locked.reserve(rowHeights.size());
  for (std::size_t i = 0; i < rowHeights.size(); ++i) {
    locked.push_back(0);
  }
  std::size_t flexibleRows = rowHeights.size();
  float remainingHeight = targetRowsHeight;

  while (flexibleRows > 0) {
    float const candidateHeight = remainingHeight / static_cast<float>(flexibleRows);
    bool lockedAny = false;
    for (std::size_t i = 0; i < rowHeights.size(); ++i) {
      if (locked[i] || rowHeights[i] <= candidateHeight + kGridLayoutEpsilon) {
        continue;
      }
      locked[i] = 1;
      remainingHeight -= rowHeights[i];
      --flexibleRows;
      lockedAny = true;
    }
    if (lockedAny) {
      continue;
    }
    for (std::size_t i = 0; i < rowHeights.size(); ++i) {
      if (!locked[i]) {
        rowHeights[i] = candidateHeight;
      }
    }
    break;
  }
}

struct GridConfig {
  std::size_t columns = 1;
  float horizontalSpacing = 0.f;
  float verticalSpacing = 0.f;
  Alignment horizontalAlignment = Alignment::Stretch;
  Alignment verticalAlignment = Alignment::Start;
};

GridConfig makeGridConfig(Grid const& grid) {
  return GridConfig{
      .columns = clampedColumns(grid.columns),
      .horizontalSpacing = grid.horizontalSpacing,
      .verticalSpacing = grid.verticalSpacing,
      .horizontalAlignment = grid.horizontalAlignment,
      .verticalAlignment = grid.verticalAlignment,
  };
}

bool sameGridScalar(float a, float b) noexcept {
  if (a == b) {
    return true;
  }
  if (!std::isfinite(a) || !std::isfinite(b)) {
    return false;
  }
  return std::fabs(a - b) <= 0.01f;
}

GridPlan planGrid(GridConfig const& config, std::vector<GridPlacement> const& placements,
                  LayoutConstraints const& constraints, std::span<Size const> measured) {
  GridPlan plan{};
  std::size_t const columns = clampedColumns(config.columns);
  bool const finiteWidth = std::isfinite(constraints.maxWidth) && constraints.maxWidth > 0.f;
  float const totalGap = static_cast<float>(columns - 1) * config.horizontalSpacing;
  float columnWidth = 0.f;
  float availableWidth = 0.f;
  if (finiteWidth) {
    availableWidth = constraints.maxWidth;
    columnWidth = std::max(0.f, (availableWidth - totalGap) / static_cast<float>(columns));
  } else {
    for (std::size_t i = 0; i < measured.size() && i < placements.size(); ++i) {
      std::size_t const span = std::max<std::size_t>(1, placements[i].colSpan);
      float const spanGap = static_cast<float>(span - 1) * config.horizontalSpacing;
      float const perCol = std::max(0.f, (measured[i].width - spanGap) / static_cast<float>(span));
      columnWidth = std::max(columnWidth, perCol);
    }
    availableWidth = columnWidth * static_cast<float>(columns) + totalGap;
  }

  plan.slots.resize(measured.size());

  std::size_t rows = 0;
  for (GridPlacement const& placement : placements) {
    rows = std::max(rows, placement.row + placement.rowSpan);
  }

  detail::SmallVector<float, 16> rowHeights;
  rowHeights.reserve(rows);
  for (std::size_t r = 0; r < rows; ++r) {
    rowHeights.push_back(0.f);
  }
  for (std::size_t i = 0; i < measured.size(); ++i) {
    GridPlacement const& placement = placements[i];
    if (placement.rowSpan == 1 && placement.row < rowHeights.size()) {
      rowHeights[placement.row] = std::max(rowHeights[placement.row], measured[i].height);
    }
  }
  for (std::size_t i = 0; i < measured.size(); ++i) {
    GridPlacement const& placement = placements[i];
    if (placement.rowSpan <= 1) {
      continue;
    }
    float const currentHeight = spannedHeight({rowHeights.data(), rowHeights.size()},
                                              placement.row, placement.rowSpan,
                                              config.verticalSpacing);
    float const deficit = measured[i].height - currentHeight;
    if (deficit <= 0.f) {
      continue;
    }
    float const perRow = deficit / static_cast<float>(placement.rowSpan);
    for (std::size_t r = placement.row; r < placement.row + placement.rowSpan && r < rowHeights.size(); ++r) {
      rowHeights[r] += perRow;
    }
  }
  stretchRowsToAssignedHeight(rowHeights, config.verticalSpacing, constraints);

  detail::SmallVector<float, 16> rowY;
  rowY.reserve(rows);
  float y = 0.f;
  for (std::size_t r = 0; r < rows; ++r) {
    rowY.push_back(y);
    y += rowHeights[r];
    if (r + 1 < rows) {
      y += config.verticalSpacing;
    }
  }

  for (std::size_t i = 0; i < measured.size(); ++i) {
    GridPlacement const& placement = placements[i];
    float const x = static_cast<float>(placement.column) * (columnWidth + config.horizontalSpacing);
    plan.slots[i] = Rect{
        x,
        placement.row < rowY.size() ? rowY[placement.row] : 0.f,
        slotWidth(placement, columnWidth, config.horizontalSpacing),
        spannedHeight({rowHeights.data(), rowHeights.size()}, placement.row, placement.rowSpan,
                      config.verticalSpacing),
    };
  }

  plan.size = Size{std::max(availableWidth, constraints.minWidth), std::max(y, constraints.minHeight)};
  return plan;
}

void layoutMountedGrid(scenegraph::SceneNode& group,
                       std::vector<MountedGridChild>& mountedChildren,
                       std::vector<Size>& measuredSizes,
                       GridConfig const& config,
                       std::vector<GridPlacement> const& placements,
                       LayoutConstraints const& constraints) {
  std::size_t const columnsCount = clampedColumns(config.columns);
  bool const finiteWidth = std::isfinite(constraints.maxWidth) && constraints.maxWidth > 0.f;
  float const totalGap = static_cast<float>(columnsCount - 1) * config.horizontalSpacing;
  float const columnWidth = finiteWidth
                                ? std::max(0.f, (constraints.maxWidth - totalGap) /
                                                    static_cast<float>(columnsCount))
                                : std::numeric_limits<float>::infinity();
  std::vector<Size> measured = measuredSizes;
  measured.resize(placements.size());
  for (MountedGridChild const& child : mountedChildren) {
    if (!child.node || child.childIndex >= placements.size()) {
      continue;
    }
    float const width = finiteWidth
                            ? slotWidth(placements[child.childIndex], columnWidth, config.horizontalSpacing)
                            : std::numeric_limits<float>::infinity();
    LayoutConstraints childConstraints{
        .maxWidth = width,
        .maxHeight = std::numeric_limits<float>::infinity(),
        .minWidth = 0.f,
        .minHeight = 0.f,
    };
    if (child.node && child.node->relayout(childConstraints, false)) {
      measured[child.childIndex] = child.node->size();
    } else {
      measured[child.childIndex] = child.node ? child.node->size() : Size{};
    }
  }
  measuredSizes = measured;
  GridPlan const plan = planGrid(config, placements, constraints, measured);
  for (MountedGridChild& child : mountedChildren) {
    if (!child.node || child.childIndex >= plan.slots.size()) {
      continue;
    }
    Rect const slot = plan.slots[child.childIndex];
    Size const currentSize = child.node->size();
    if (!sameGridScalar(currentSize.width, slot.width) ||
        !sameGridScalar(currentSize.height, slot.height) ||
        child.node->isSubtreeLayoutDirty()) {
      child.node->relayout(fixedConstraints(Size{slot.width, slot.height}), true);
    }
    Rect const bounds = child.node->bounds();
    Point const current = child.node->position();
    Vec2 const localOffset{current.x - child.layoutOrigin.x,
                           current.y - child.layoutOrigin.y};
    Point const origin{
        slot.x + alignedOffset(slot.width, bounds.width, config.horizontalAlignment),
        slot.y + alignedOffset(slot.height, bounds.height, config.verticalAlignment),
    };
    child.node->setPosition(Point{origin.x + localOffset.x, origin.y + localOffset.y});
    child.layoutOrigin = origin;
  }
  group.setSize(plan.size);
}

} // namespace

Size Grid::measure(MeasureContext& ctx, LayoutConstraints const& constraints,
                   LayoutHints const&, TextSystem& textSystem) const {
  ContainerMeasureScope scope(ctx);
  std::size_t const columnsCount = clampedColumns(columns);
  bool const finiteWidth = std::isfinite(constraints.maxWidth) && constraints.maxWidth > 0.f;
  float const totalGap = static_cast<float>(columnsCount - 1) * horizontalSpacing;
  float const columnWidth = finiteWidth
                                ? std::max(0.f, (constraints.maxWidth - totalGap) /
                                                    static_cast<float>(columnsCount))
                                : std::numeric_limits<float>::infinity();
  detail::SmallVector<Size, 16> measured;
  measured.reserve(children.size());
  std::vector<GridPlacement> const placements = placeGridItems(*this, children.size());
  for (std::size_t i = 0; i < children.size(); ++i) {
    float const width = finiteWidth
                            ? slotWidth(placements[i], columnWidth, horizontalSpacing)
                            : std::numeric_limits<float>::infinity();
    LayoutConstraints childConstraints{
        .maxWidth = width,
        .maxHeight = std::numeric_limits<float>::infinity(),
        .minWidth = 0.f,
        .minHeight = 0.f,
    };
    measured.push_back(measureChild(children[i], ctx, childConstraints, textSystem));
  }
  return planGrid(makeGridConfig(*this), placements, constraints, {measured.data(), measured.size()}).size;
}

std::unique_ptr<scenegraph::SceneNode> Grid::mount(MountContext& ctx) const {
  ContainerMeasureScope scope(ctx.measureContext());
  GridConfig const config = makeGridConfig(*this);
  std::size_t const columnsCount = config.columns;
  bool const finiteWidth =
      std::isfinite(ctx.constraints().maxWidth) && ctx.constraints().maxWidth > 0.f;
  float const totalGap = static_cast<float>(columnsCount - 1) * horizontalSpacing;
  float const columnWidth = finiteWidth
                                ? std::max(0.f, (ctx.constraints().maxWidth - totalGap) /
                                                    static_cast<float>(columnsCount))
                                : std::numeric_limits<float>::infinity();

  std::vector<Size> measured;
  measured.reserve(children.size());
  auto placements = std::make_shared<std::vector<GridPlacement>>(placeGridItems(*this, children.size()));
  for (std::size_t i = 0; i < children.size(); ++i) {
    float const width = finiteWidth
                            ? slotWidth((*placements)[i], columnWidth, horizontalSpacing)
                            : std::numeric_limits<float>::infinity();
    LayoutConstraints childConstraints{
        .maxWidth = width,
        .maxHeight = std::numeric_limits<float>::infinity(),
        .minWidth = 0.f,
        .minHeight = 0.f,
    };
    measured.push_back(measureChild(children[i], ctx.measureContext(), childConstraints, ctx.textSystem()));
  }

  GridPlan const plan = planGrid(config, *placements, ctx.constraints(), measured);
  auto group = std::make_unique<scenegraph::SceneNode>(Rect{0.f, 0.f, plan.size.width, plan.size.height});
  auto measuredSizes = std::make_shared<std::vector<Size>>(std::move(measured));
  auto mountedChildren = std::make_shared<std::vector<MountedGridChild>>();
  mountedChildren->reserve(children.size());
  for (std::size_t i = 0; i < children.size(); ++i) {
    Rect const slot = plan.slots[i];
    ctx.measureContext().setChildIndex(i);
    MountContext childCtx = ctx.childWithSharedScope(fixedConstraints(Size{slot.width, slot.height}), {});
    auto childNode = children[i].mount(childCtx);
    if (childNode) {
      Rect const bounds = childNode->bounds();
      Point const origin{
          slot.x + alignedOffset(slot.width, bounds.width, horizontalAlignment),
          slot.y + alignedOffset(slot.height, bounds.height, verticalAlignment),
      };
      detail::setLayoutPosition(*childNode, origin);
      mountedChildren->push_back(MountedGridChild{childNode.get(), origin, i});
      group->appendChild(std::move(childNode));
    }
  }
  auto* rawGroup = group.get();
  rawGroup->setLayoutConstraints(ctx.constraints());
  rawGroup->setRelayout([rawGroup, mountedChildren, measuredSizes, config, placements](
                            LayoutConstraints const& constraints) mutable {
    layoutMountedGrid(*rawGroup, *mountedChildren, *measuredSizes, config, *placements, constraints);
  });
  return group;
}

} // namespace lambdaui
