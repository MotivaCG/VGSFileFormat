// VGS: a copy of Epic's GaussianSplat renderer (UE 5.9.0, CL 61469031), renamed by plugins/unreal/tools/copy_epic_splat_renderer.py.
// What VGS changed is marked "VGS CHANGE"; see plugins/unreal/EPIC_RENDERER_COPY.md.
// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "Containers/Array.h"
#include "Math/IntRect.h"

namespace VGSSplat
{
	struct FRenderTile
	{
		FIntRect Rect;
		uint32 MinSortKey = 0;
		uint32 MaxSortKey = MAX_uint32;
		uint32 DepthSlice = 0;
	};

	TArray<FRenderTile> BuildRenderTiles(const FIntRect& ViewRect, int32 SubdivisionLevel, uint32 SortKeyMask);
	uint32 CalcTileSplatCapacity(uint64 BudgetInBytes, uint64 SubmittedSplatCount, uint64 MaxSplatsPerBuffer, bool bGatherShadedSplats);
}
