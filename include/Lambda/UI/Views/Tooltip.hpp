#pragma once

/// \file Lambda/UI/Views/Tooltip.hpp
///
/// Part of the Lambda public API.


#include <Lambda/UI/Views/PopoverPlacement.hpp>

#include <source_location>
#include <string>

namespace lambdaui {

struct TooltipConfig {
  std::string text;
  PopoverPlacement placement = PopoverPlacement::Above;
  int delayMs = 0;
};

void useTooltip(TooltipConfig const& config,
                std::source_location location = std::source_location::current());
void useTooltip(std::string text,
                std::source_location location = std::source_location::current());

} // namespace lambdaui
