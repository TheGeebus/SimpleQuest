// Copyright (c) 2026 Greg Bussell
// SPDX-License-Identifier: MIT

#pragma once

#include "CoreMinimal.h"
#include "SignalRoutingFlags.generated.h"

/** How far down the tag hierarchy a subscription listens. */
UENUM(BlueprintType)
enum class ESignalRoutingMode : uint8
{
    ExactMatch   UMETA(DisplayName = "Exact Match", ToolTip = "Hear only events published on this exact tag."),
    Descendants  UMETA(DisplayName = "Descendants", ToolTip = "Hear events published on this tag or on any tag beneath it. The default."),
};

namespace FSignalRoutingDefaults
{
    /** The default for every subscribe call: hear the tag itself and everything beneath it. */
    inline constexpr ESignalRoutingMode HierarchicalSubscribe = ESignalRoutingMode::Descendants;

    /** Hear the tag itself and nothing beneath it. */
    inline constexpr ESignalRoutingMode ExactOnly = ESignalRoutingMode::ExactMatch;

    /** True when a subscription with this mode hears events published beneath its tag. */
    inline constexpr bool IncludesDescendants(ESignalRoutingMode Mode)
    {
        return Mode == ESignalRoutingMode::Descendants;
    }
}

