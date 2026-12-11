// VGS: a copy of Epic's GaussianSplat renderer (UE 5.9.0, CL 61469031), renamed by plugins/unreal/tools/copy_epic_splat_renderer.py.
// What VGS changed is marked "VGS CHANGE"; see plugins/unreal/EPIC_RENDERER_COPY.md.
// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#pragma once

#include "CoreTypes.h"
#include "VGSSplatRenderTile.h"
#include "RenderGraphFwd.h"

namespace VGSSplat
{
	struct FRenderContext
	{
		uint32 SourceSplatCount;
		uint32 SourceClusterCount;
		uint32 SplatCapacity;
		uint32 ClusterCapacity;
		uint32 SplatIndexOffset;
		bool bGPUDriven;
		FRenderTile Tile;
	};

	struct FStatsSubmission
	{
		uint32 NumProxies = 0;
		uint32 NumClusters = 0;
		uint32 NumSplats = 0;
	};

	struct FRenderBuffers
	{
		FRDGBufferRef ClusterIndices = nullptr;
		FRDGBufferRef ClusterCount = nullptr;
		FRDGBufferRef ReservedSplatCount = nullptr;
		FRDGBufferRef ShadedSplats = nullptr;
		FRDGBufferRef SplatCount = nullptr;
		FRDGBufferRef SortKeys[2] = {};
		FRDGBufferRef SortValues[2] = {};
		FRDGBufferRef GatheredSplats = nullptr;
		FRDGBufferRef ShadeIndirectArgs = nullptr;
		FRDGBufferRef DrawIndirectArgs = nullptr;
		FRDGBufferRef Overflow = nullptr;
		FRDGTextureRef StochasticDepth = nullptr;

		uint64 GetSizeInBytes() const;
	};
}
