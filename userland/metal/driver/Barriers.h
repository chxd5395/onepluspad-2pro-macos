// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#import "Hazards.h"
#import "Memory.h"

NS_ASSUME_NONNULL_BEGIN

using Hazards = HazardTracker<AdrenoMemory>;
using Accesses = AccessTable<AdrenoMemory>;

Units unitsOf(MTLRenderStages stages);
Units everyUnitOf(MTLStages stages);                   // that runs in them, as Metal 4's barriers and fences name them
void record(VkCommandBuffer, const Barrier &, VkDependencyFlags = 0);

NS_ASSUME_NONNULL_END
