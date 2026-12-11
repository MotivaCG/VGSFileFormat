// VGS: a copy of Epic's GaussianSplat renderer (UE 5.9.0, CL 61469031), renamed by plugins/unreal/tools/copy_epic_splat_renderer.py.
// What VGS changed is marked "VGS CHANGE"; see plugins/unreal/EPIC_RENDERER_COPY.md.
// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VGSSplatRendererModule.h"

#include "VGSSplatInverseToneCurveLUTCache.h"
#include "VGSSplatRenderStats.h"
#include "VGSSplatCommon.h"
#include "SplatRendererShare.h" // VGS CHANGE
#include "Features/IModularFeatures.h"
namespace VGSSplat { ISplatRendererShare& GetRendererShare(); } // VGSSplatViewExtension.cpp
// VGS CHANGE: no FGaussianSplatRendererRegistry registration. Epic's UGaussianSplatComponents
// are drawn by Epic's renderer; this copy draws only the sources registered with it.

FVGSSplatRendererModule::~FVGSSplatRendererModule() = default;

void FVGSSplatRendererModule::StartupModule()
{
	InverseToneCurveLUTCache = MakeShared<VGSSplat::FInverseToneCurveLUTCache, ESPMode::ThreadSafe>();
	RenderStats = MakeUnique<VGSSplat::FRenderStats>();
	// VGS CHANGE: offered to the other plugin's renderer, for one sort of both (SplatRendererShare.h).
	IModularFeatures::Get().RegisterModularFeature(ISplatRendererShare::GetModularFeatureName(), &VGSSplat::GetRendererShare());
}

void FVGSSplatRendererModule::ShutdownModule()
{
	IModularFeatures::Get().UnregisterModularFeature(ISplatRendererShare::GetModularFeatureName(), &VGSSplat::GetRendererShare()); // VGS CHANGE
	InverseToneCurveLUTCache.Reset();

	RenderStats.Reset();
}

FRHITexture* FVGSSplatRendererModule::GetInverseToneCurveLUTRHI_RenderThread(bool bInvertExpandGamut)
{
	return InverseToneCurveLUTCache ? InverseToneCurveLUTCache->GetRHI_RenderThread(bInvertExpandGamut) : nullptr;
}

// VGS CHANGE: Epic defines this log category in its GaussianSplat module, which is not copied.
DEFINE_LOG_CATEGORY(LogVGSSplat);

IMPLEMENT_MODULE(FVGSSplatRendererModule, VGSSplatRenderer)
