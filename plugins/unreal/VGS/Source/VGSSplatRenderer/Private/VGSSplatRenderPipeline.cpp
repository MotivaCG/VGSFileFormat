// VGS: a copy of Epic's GaussianSplat renderer (UE 5.9.0, CL 61469031), renamed by plugins/unreal/tools/copy_epic_splat_renderer.py.
// What VGS changed is marked "VGS CHANGE"; see plugins/unreal/EPIC_RENDERER_COPY.md.
// Copyright Epic Games, Inc. All Rights Reserved.
// Use of this file is governed by the Unreal Engine End User License Agreement in LICENSE.txt (https://www.unrealengine.com/eula), unless a custom license from Epic governs your use.

#include "VGSSplatRenderPipeline.h"

#include "VGSSplatCluster.h"
#include "VGSSplatInverseToneCurveLUT.h"
#include "VGSSplatRenderStats.h"
#include "VGSSplatRenderContext.h"
#include "VGSSplatRenderTile.h"

#include "SceneView.h"
#include "ScreenPass.h"
#include "GPUSort.h"
#include "Misc/EngineVersionComparison.h"
// Engine exports GetGPUSortPassCount only from 5.8; before, the same count here
// (GPUSort.cpp: 32-bit keys sorted 4 bits a pass, a pass for each digit the mask touches).
#if UE_VERSION_OLDER_THAN(5, 8, 0)
static int32 VGSSplatGPUSortPassCount(uint32 KeyMask)
{
	int32 Passes = 0;
	for (int32 Shift = 0; Shift < 32; Shift += 4)
	{
		Passes += ((KeyMask >> Shift) & 15u) != 0 ? 1 : 0;
	}
	return Passes;
}
#define GetGPUSortPassCount VGSSplatGPUSortPassCount
#endif
#include "GlobalShader.h"
#include "ShaderParameterStruct.h"
#include "ShaderCompilerCore.h"
#include "RenderGraphUtils.h"
#include "RenderGraphResources.h"
#include "PixelShaderUtils.h"
#include "RHIStaticStates.h"
#include "CommonRenderResources.h"
#include "DataDrivenShaderPlatformInfo.h"
#include "ProfilingDebugging/RealtimeGPUProfiler.h"
#include "PixelFormat.h"
#include "RHIGlobals.h"
#include "BlueNoise.h"
#include "SystemTextures.h"
#include "SceneRendering.h"
#include "RenderUtils.h" // VGS CHANGE: IsForwardShadingEnabled, Substrate::IsSubstrateEnabled
#include "Runtime/Launch/Resources/Version.h" // VGS CHANGE: the copy builds against Unreal 5.6 and later

// VGS CHANGE: what Epic's 5.9 renderer uses that older engines lack. Before 5.9 there is no
// SortGPUBuffersIndirect (the GPU-driven pipeline sorts a count the GPU wrote), and no
// VET_UInt2 (vertex attribute fetch, for platforms whose vertex shaders cannot read buffers):
// the GPU-driven pipeline is off there, and vertex attribute fetch is never chosen, which on
// Win64, the only platform the plugins build for, it is not anyway.
#define VGSSPLAT_ENGINE_5_9 (ENGINE_MAJOR_VERSION > 5 || (ENGINE_MAJOR_VERSION == 5 && ENGINE_MINOR_VERSION >= 9))
#include "Math/ScaleMatrix.h"
#include "Math/TranslationMatrix.h"

DECLARE_GPU_STAT(VGSSplat);

static TAutoConsoleVariable<int32> CVarVGSSplatDebug(
	TEXT("r.VGSSplat.Debug"),
	0,
	TEXT("Enables debugging environment (default = 0)"),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarVGSSplatTileSize(
	TEXT("r.VGSSplat.TileSize"),
	8,
	TEXT("The dimension for tiled rasterization (default = 8)"),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarVGSSplatMaxSplatOverlap(
	TEXT("r.VGSSplat.MaxSplatOverlap"),
	16,
	TEXT("The maximum number of splat overlap to support (default = 16)\n")
	TEXT("Presented as the high-water mark for splat budget allocation: NumSplats * MaxSplatOverlap"),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarVGSSplatHardwareRasterization(
	TEXT("r.VGSSplat.HardwareRasterization"),
	1,
	TEXT("Use hardware rasterization (VS+PS) instead of tiled compute (default = 1)"),
	ECVF_RenderThreadSafe | ECVF_ReadOnly);

static TAutoConsoleVariable<int32> CVarVGSSplatGPUDrivenPipeline(
	TEXT("r.VGSSplat.Debug.GPUDrivenPipeline"),
	1,
	TEXT("Enables GPU-Driven Pipeline (default = 1)\n")
	TEXT("Requires debug mode to toggle"),
	ECVF_RenderThreadSafe | ECVF_ReadOnly);

static TAutoConsoleVariable<int32> CVarVGSSplatBlueNoise(
	TEXT("r.VGSSplat.BlueNoise"),
	1,
	TEXT("Determines if Blue Noise is used (default = 1)"),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarVGSSplatDepth(
	TEXT("r.VGSSplat.Depth"),
	0,
	TEXT("Determines if Gaussian Splats write to the depth buffer:\n")
	TEXT("0 = off (default)\n")
	TEXT("1 = hardware depth\n")
	TEXT("2 = stochastic depth\n")
	TEXT("3 = expected depth"),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarVGSSplatStochasticDepthFormat(
	TEXT("r.VGSSplat.StochasticDepthFormat"),
	1,
	TEXT("Backing format for depth:\n")
	TEXT("0 = 8-bit unorm\n")
	TEXT("1 = 16-bit unorm (default)\n")
	TEXT("2 = 16-bit floating point\n")
	TEXT("3 = 32-bit floating point\n"),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarVGSSplatVelocity(
	TEXT("r.VGSSplat.Velocity"),
	0,
	TEXT("Self-illuminated captures: write camera-motion-only velocity with depth (default = 0).\n")
	TEXT("Shaded captures always write computed camera and object motion with their GBuffer surface."),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<float> CVarVGSSplatHardwareRasterizationOpacityThreshold(
	TEXT("r.VGSSplat.HardwareRasterization.OpacityThreshold"),
	0.001f,
	TEXT("Minimum alpha for a fragment to be accepted (default = 0.001)"),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<float> CVarVGSSplatShadingOpacityThreshold(
	TEXT("r.VGSSplat.Shading.OpacityThreshold"),
	0.0f,
	TEXT("Minimum alpha for a Gaussian to be shaded (default = 0)"),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarVGSSplatShadingFrustumCull(
	TEXT("r.VGSSplat.Debug.FrustumCull"),
	1,
	TEXT("Apply frustum culling during shading (default = 1)\n")
	TEXT("Requires debug mode to toggle"),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarVGSSplatClusterCulling(
	TEXT("r.VGSSplat.Debug.ClusterCulling"),
	1,
	TEXT("Apply view-based culling to clusters (default = 1)\n")
	TEXT("Requires debug mode to toggle"),
	ECVF_RenderThreadSafe | ECVF_ReadOnly);

static TAutoConsoleVariable<float> CVarVGSSplatExpectedDepthScale(
	TEXT("r.VGSSplat.ExpectedDepthScale"),
	100.0f,
	TEXT("The scaling divisor when computing expected depth (default = 100)"),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarVGSSplatSortQuality(
	TEXT("r.VGSSplat.SortQuality"),
	3,
	TEXT("Depth sort precision, lower bit-count leads to faster sorting with less stability\n")
	TEXT("0 = Reference, 32-bit precision \n")
	TEXT("1 = Low, 16-bit precision \n")
	TEXT("2 = Medium, 20-bit precision\n")
	TEXT("3 = High, 24-bit precision (default)"),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarVGSSplatGatherShadedSplats(
	TEXT("r.VGSSplat.GatherShadedSplats"),
	-1,
	TEXT("Gather shaded splats into sorted order. Required for ES 3.1, optional for SM5\n")
	TEXT("-1 = auto-detect for the current platform (default)\n")
	TEXT(" 0 = off\n")
	TEXT(" 1 = on"),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarVGSSplatVertexAttributeFetch(
	TEXT("r.VGSSplat.VertexAttributeFetch"),
	-1,
	TEXT("Use per-instance vertex attributes instead of SRV input during hardware rasterization\n")
	TEXT("Required for ES 3.1, optional for SM5\n")
	TEXT("-1 = auto-detect for the current platform (default)\n")
	TEXT(" 0 = off\n")
	TEXT(" 1 = on"),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarVGSSplatEmulateGLES31(
	TEXT("r.VGSSplat.EmulateGLES31"),
	0,
	TEXT("Emulate execution for GL ES 3.1 (default=0)"),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarVGSSplatLOD(
	TEXT("r.VGSSplat.LOD"),
	-1,
	TEXT("Determines active LOD setting\n")
	TEXT("-1: Screen-based LOD (default)\n")
	TEXT(" 0: LOD Level 0\n")
	TEXT(" 1: LOD Level 1\n")
	TEXT(" X: LOD Level X"),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<float> CVarVGSSplatErrorThreshold(
	TEXT("r.VGSSplat.ErrorThreshold"),
	1.0f,
	TEXT("Error Threshold for LOD in pixels (default=1)"),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarVGSSplatFalloff(
	TEXT("r.VGSSplat.Falloff"),
	1,
	TEXT("Gaussian falloff function used during rasterization\n")
	TEXT("0: Standard Gaussian falloff, truncated at the boundary\n")
	TEXT("1: C0 continuous, peak normalized. Drives falloff to 0 at the boundary, and normalized based on peak intensity (default)\n")
	TEXT("2: C0 continuous, mass normalized. Drives falloff to 0 at the boundary, and normalized based on integrated energy\n")
	TEXT("3: C1 continuous, peak normalized. Drives falloff and slope to 0 at the boundary, and normalized based on peak intensity\n")
	TEXT("4: C1 continuous, mass normalized. Drives falloff and slope to 0 at the boundary, and normalized based on integrated energy"),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarVGSSplatDownsampleFactor(
	TEXT("r.VGSSplat.DownsampleFactor"),
	1,
	TEXT("Integer divisor applied to rendered viewport (default = 1)"),
	ECVF_Scalability | ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarVGSSplatTileRendering(
	TEXT("r.VGSSplat.TileRendering"),
	2, // VGS CHANGE: was 0, and only 0 or 1
	TEXT("Enables tile rendering, which adds support for overlapping splat datasets:\n")
	TEXT("0 = off, each dataset sorted and drawn on its own\n")
	TEXT("1 = on\n")
	TEXT("2 = on when a view draws more than one dataset (default)"),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarVGSSplatTileSubdivisionLevel(
	TEXT("r.VGSSplat.TileRendering.SubdivisionLevel"),
	1,
	TEXT("Uniformly subdivides tiling parameters\n")
	TEXT("0: 1 global tile\n")
	TEXT("1: 8 tiles (default)\n")
	TEXT("2: 64 tiles"),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarVGSSplatTileSplatBudgetMB(
	TEXT("r.VGSSplat.TileRendering.SplatBudgetMB"),
	-1,
	TEXT("Determines splat buffer allocation size in MB\n")
	TEXT("When set to -1, the allocation size corresponds the largest data set being rendered (default = -1)"),
	ECVF_RenderThreadSafe);

namespace
{
	int32 GetTileSize()
	{
		return FMath::Max(CVarVGSSplatTileSize.GetValueOnRenderThread(), 1);
	}

	int32 GetMaxSplatOverlap()
	{
		return FMath::Max(CVarVGSSplatMaxSplatOverlap.GetValueOnRenderThread(), 1);
	}

	bool IsDebug()
	{
		return CVarVGSSplatDebug.GetValueOnRenderThread() != 0;
	}

	enum class EVGSSplatDepthMode : uint8
	{
		Off = 0,
		Hardware = 1,
		Stochastic = 2,
		Expected = 3
	};

	EVGSSplatDepthMode GetDepthMode()
	{
		return static_cast<EVGSSplatDepthMode>(FMath::Clamp(CVarVGSSplatDepth.GetValueOnRenderThread(), 0, 3));
	}

	bool IsBlueNoiseEnabled()
	{
		return CVarVGSSplatBlueNoise.GetValueOnRenderThread() != 0;
	}

	EPixelFormat GetStochasticDepthFormat()
	{
		switch (CVarVGSSplatStochasticDepthFormat.GetValueOnRenderThread())
		{
		case 0:  return PF_G8;
		case 1:  return PF_G16;
		case 2:  return PF_R16F;
		default: return PF_R32_FLOAT;
		}
	}

	bool IsVelocityEnabled()
	{
		return CVarVGSSplatVelocity.GetValueOnRenderThread() != 0;
	}

	float GetHardwareRasterizationOpacityThreshold()
	{
		return FMath::Max(CVarVGSSplatHardwareRasterizationOpacityThreshold.GetValueOnRenderThread(), 0.0f);
	}

	float GetShadingOpacityThreshold()
	{
		return FMath::Max(CVarVGSSplatShadingOpacityThreshold.GetValueOnRenderThread(), 0.0f);
	}

	bool IsFrustumCullingEnabledForShading()
	{
		return CVarVGSSplatShadingFrustumCull.GetValueOnRenderThread() != 0;
	}

	bool IsClusterCullingEnabled()
	{
		return CVarVGSSplatClusterCulling.GetValueOnRenderThread() != 0;
	}

	bool PlatformSupportsWaveOps(EShaderPlatform ShaderPlatform)
	{
		return FDataDrivenShaderPlatformInfo::GetSupportsWaveOperations(ShaderPlatform) == ERHIFeatureSupport::RuntimeGuaranteed;
	}

	int32 GetSortKeyBits(EShaderPlatform ShaderPlatform)
	{
		int32 SortKeyBits = 32;

		if (VGSSplat::IsHardwareRasterization(ShaderPlatform))
		{
			int32 SortKeyMode = CVarVGSSplatSortQuality.GetValueOnRenderThread();
			switch (SortKeyMode)
			{
			case 1:
				SortKeyBits = 16;
				break;
			case 2:
				SortKeyBits = 20;
				break;
			case 3:
				SortKeyBits = 24;
				break;
			//case 0:
			//default:
			//	SortKeyBits = 32;
			}
		}

		return SortKeyBits;
	}

	// Bits set in the radix-sort KeyMask (drives GetGPUSortPassCount): low N bits.
	uint32 GetSortKeyMask(EShaderPlatform ShaderPlatform)
	{
		const int32 Bits = GetSortKeyBits(ShaderPlatform);
		return (Bits >= 32) ? 0xFFFFFFFFu : ((1u << Bits) - 1u);
	}

	float GetExpectedDepthScale()
	{
		return FMath::Max(CVarVGSSplatExpectedDepthScale.GetValueOnRenderThread(), 0.001f);
	}

	enum class EVGSSplatFalloff : uint8
	{
		Standard = 0,
		C0_PeakNormalized = 1,
		C0_MassNormalized = 2,
		C1_PeakNormalized = 3,
		C1_MassNormalized = 4
	};

	EVGSSplatFalloff GetFalloff()
	{
		return static_cast<EVGSSplatFalloff>(FMath::Clamp(CVarVGSSplatFalloff.GetValueOnRenderThread(), 0, 4));
	}

	FVector3f GetFalloffParameters()
	{
		const float RadiusSquared = GAUSSIAN_SPLAT_RADIUS_SQUARED;
		const float E = FMath::Exp(-RadiusSquared);

		// Gaussian function falloff applied in the form:
		// A * exp(-r^2) + B * r^2 + C
		// E = exp(-R^2), R = GAUSSIAN_SPLAT_RADIUS
		switch (GetFalloff())
		{
			// (exp(-r^2) - E) / (1 - E)
			case EVGSSplatFalloff::C0_PeakNormalized:
			{
				const float Scale = 1.0f / (1.0f - E);
				return FVector3f(Scale, 0.0f, -E * Scale);
			}
			// (exp(-r^2) - E) / (1 - E * (1 + R^2))
			case EVGSSplatFalloff::C0_MassNormalized:
			{
				const float Scale = 1.0f / (1.0f - E * (1.0f + RadiusSquared));
				return FVector3f(Scale, 0.0f, -E * Scale);
			}
			// (exp(-r^2) + E * r^2 - E * (1 + R^2)) / (1 - E * (1 + R^2))
			case EVGSSplatFalloff::C1_PeakNormalized:
			{
				const float Scale = 1.0f / (1.0f - E * (1.0f + RadiusSquared));
				return FVector3f(Scale, E * Scale, -E * (1.0f + RadiusSquared) * Scale);
			}
			// (exp(-r^2) + E * r^2 - E * (1 + R^2)) / I, with I = (1 - E) + 0.5 * E * R^4 - E * (1 + R^2) * R^2
			case EVGSSplatFalloff::C1_MassNormalized:
			{
				const float Integral = (1.0f - E) + 0.5f * E * RadiusSquared * RadiusSquared - E * (1.0f + RadiusSquared) * RadiusSquared;
				const float Scale = 1.0f / Integral;
				return FVector3f(Scale, E * Scale, -E * (1.0f + RadiusSquared) * Scale);
			}
			// exp(-r^2)
			default:
				return FVector3f(1.0f, 0.0f, 0.0f);
		}
	}

	bool IsGLES31EmulationEnabled()
	{
		return CVarVGSSplatEmulateGLES31.GetValueOnRenderThread() != 0;
	}

	int32 GetDownsampleFactor()
	{
		return FMath::Clamp(CVarVGSSplatDownsampleFactor.GetValueOnRenderThread(), 1, 8);
	}

	bool IsFeatureLevelES31(EShaderPlatform ShaderPlatform)
	{
		return FDataDrivenShaderPlatformInfo::GetMaxFeatureLevel(ShaderPlatform) == ERHIFeatureLevel::ES3_1;
	}

	// ES 3.1 restricts thread group to 128
	constexpr int32 VGSSplatMaxES31ThreadGroupSize = 128;
	bool PlatformSupportsThreadGroupSize(EShaderPlatform ShaderPlatform, int32 ThreadGroupSize)
	{
		return ThreadGroupSize <= VGSSplatMaxES31ThreadGroupSize || !IsFeatureLevelES31(ShaderPlatform);
	}

	bool PlatformSupportsSoftwareRasterization(EShaderPlatform ShaderPlatform)
	{
		return !IsFeatureLevelES31(ShaderPlatform);
	}

	bool PlatformSupportsStochasticDepth(EShaderPlatform ShaderPlatform)
	{
		return !IsFeatureLevelES31(ShaderPlatform);
	}

	bool SupportsSplatScratch(bool bHWRaster)
	{
		const EPixelFormatCapabilities RequiredCapabilities = EPixelFormatCapabilities::Texture2D
			| EPixelFormatCapabilities::TextureSample
			| EPixelFormatCapabilities::TextureLoad
			| EPixelFormatCapabilities::RenderTarget
			| (bHWRaster ? EPixelFormatCapabilities::TextureBlendable
				: EPixelFormatCapabilities::UAV | EPixelFormatCapabilities::TypedUAVLoad | EPixelFormatCapabilities::TypedUAVStore);
		
		const bool bSupported = GSupportsRenderTargetFormat_PF_FloatRGBA
			&& GPixelFormats[PF_FloatRGBA].Supported
			&& UE::PixelFormat::HasCapabilities(PF_FloatRGBA, RequiredCapabilities);
		
		static bool bWarnedUnsupportedScratch = false;
		if (!bSupported && !bWarnedUnsupportedScratch)
		{
			// VGS CHANGE: UE_LOG, as UE_LOGF is new in 5.9 and the copy also builds on earlier engines.
			UE_LOG(LogVGSSplat, Warning, TEXT("Gaussian Splat RGBA16F scratch capabilities are unavailable. Inverse tone curve and expected depth are unavailable on unsupported rasterization paths."));
			bWarnedUnsupportedScratch = true;
		}

		return bSupported;
	}

	EVGSSplatDepthMode GetDepthMode(EShaderPlatform ShaderPlatform)
	{
		const EVGSSplatDepthMode Mode = GetDepthMode();
		if (Mode == EVGSSplatDepthMode::Stochastic
			&& (!PlatformSupportsStochasticDepth(ShaderPlatform) || IsGLES31EmulationEnabled()))
		{
			// Degrade to a plain depth write rather than silently rendering without depth.
			return EVGSSplatDepthMode::Hardware;
		}

		if (Mode == EVGSSplatDepthMode::Expected
			&& !SupportsSplatScratch(VGSSplat::IsHardwareRasterization(ShaderPlatform)))
		{
			// Expected depth uses RGBA16F for both color transmittance and depth moments.
			return EVGSSplatDepthMode::Hardware;
		}

		return Mode;
	}

	// Sorting splats is required if the platform does not support SRVs in Vertex Shading
	bool IsGatherShadedSplatsEnabled(EShaderPlatform ShaderPlatform)
	{
		if (IsGLES31EmulationEnabled())
		{
			return true;
		}

		const int32 Mode = CVarVGSSplatGatherShadedSplats.GetValueOnRenderThread();
		if (Mode >= 0)
		{
			return Mode != 0;
		}

		// TODO: Confirm that tiled GPUs perform better with the gather stage
		return !FDataDrivenShaderPlatformInfo::GetSupportsVertexShaderSRVs(ShaderPlatform)
			|| FDataDrivenShaderPlatformInfo::GetTargetsTiledGPU(ShaderPlatform);
	}

	// Vertex attribute fetch is required if the platform does not support SRVs in Vertex Shading
	bool IsVertexAttributeFetchEnabled(EShaderPlatform ShaderPlatform)
	{
#if !VGSSPLAT_ENGINE_5_9
		return false; // VGS CHANGE: no VET_UInt2 before 5.9 (above)
#else
		if (IsGLES31EmulationEnabled())
		{
			return true;
		}

		if (!FDataDrivenShaderPlatformInfo::GetSupportsVertexShaderSRVs(ShaderPlatform))
		{
			return true;
		}

		const int32 Mode = CVarVGSSplatVertexAttributeFetch.GetValueOnRenderThread();
		if (Mode >= 0)
		{
			return Mode != 0;
		}

		return false;
#endif
	}
}

static FScreenPassTextureViewport GetSplatViewport(const FScreenPassRenderTarget& Output, int32 DownsampleFactor)
{
	if (DownsampleFactor > 1)
	{
		const FIntRect ViewRect(FIntPoint::ZeroValue, FIntPoint::DivideAndRoundUp(Output.ViewRect.Size(), DownsampleFactor));
		return FScreenPassTextureViewport(ViewRect.Size(), ViewRect);
	}
	return FScreenPassTextureViewport(Output);
}

static TUniformBufferRef<FViewUniformShaderParameters> CreateDownsampledViewUniformBuffer(const FSceneView& InView, const FScreenPassTextureViewport& Viewport)
{
	const FViewInfo& View = static_cast<const FViewInfo&>(InView);

	FViewUniformShaderParameters DownsampledViewParameters = *View.CachedViewUniformShaderParameters;
	View.SetupViewRectUniformBufferParameters(DownsampledViewParameters, Viewport.Extent, Viewport.Rect, View.ViewMatrices, View.PrevViewInfo.ViewMatrices);
	return TUniformBufferRef<FViewUniformShaderParameters>::CreateUniformBufferImmediate(DownsampledViewParameters, UniformBuffer_SingleFrame);
}

bool VGSSplat::IsHardwareRasterization()
{
	return CVarVGSSplatHardwareRasterization.GetValueOnRenderThread() != 0
		|| IsGLES31EmulationEnabled();
}

bool VGSSplat::IsHardwareRasterization(EShaderPlatform ShaderPlatform)
{
	return IsHardwareRasterization() || !PlatformSupportsSoftwareRasterization(ShaderPlatform);
}

bool VGSSplat::IsGPUDrivenPipeline()
{
#if !VGSSPLAT_ENGINE_5_9
	return false; // VGS CHANGE: no SortGPUBuffersIndirect before 5.9 (above)
#else
	return CVarVGSSplatHardwareRasterization.GetValueOnRenderThread() != 0 &&
		CVarVGSSplatGPUDrivenPipeline.GetValueOnRenderThread() != 0;
#endif
}

struct FShadedVGSSplatData
{
	FVector4f Position;
	FVector4f Axes;
	FVector4f Color;
};

struct FPackedShadedVGSSplatData
{
	uint32 Data[6];
};
// Mirrors FPackedShadedVGSSplatData in VGSSplatCommon.ush
static_assert(sizeof(FPackedShadedVGSSplatData) == 24, "Packed shaded splat stride must match the shader layout");

constexpr uint32 VGSSplatPackedRecordUInt32Count = sizeof(FPackedShadedVGSSplatData) / sizeof(uint32);

// Attribute layout must match FPackedShadedVGSSplatData
class FVGSSplatInstanceVertexDeclaration : public FRenderResource
{
public:
	FVertexDeclarationRHIRef VertexDeclarationRHI;

	virtual ~FVGSSplatInstanceVertexDeclaration() = default;

	virtual void InitRHI(FRHICommandListBase& RHICmdList) override
	{
#if VGSSPLAT_ENGINE_5_9 // VGS CHANGE
		// TODO: Consider VET_Half2 for implicit floating-point conversion if platform supports it
		constexpr uint16 Stride = sizeof(FPackedShadedVGSSplatData);
		FVertexDeclarationElementList Elements;
		Elements.Add(FVertexElement(0,  0, VET_UInt2, 0, Stride, /*bUseInstanceIndex*/ true)); // ViewZ, NDC
		Elements.Add(FVertexElement(0,  8, VET_UInt2, 1, Stride, /*bUseInstanceIndex*/ true)); // Axes
		Elements.Add(FVertexElement(0, 16, VET_UInt2, 2, Stride, /*bUseInstanceIndex*/ true)); // Color
		VertexDeclarationRHI = PipelineStateCache::GetOrCreateVertexDeclaration(Elements);
#endif // else never used (IsVertexAttributeFetchEnabled)
	}

	virtual void ReleaseRHI() override
	{
		VertexDeclarationRHI.SafeRelease();
	}
};

static TGlobalResource<FVGSSplatInstanceVertexDeclaration> GVGSSplatInstanceVertexDeclaration;

// Mirrors FVGSSplatCluster in VGSSplatCommon.ush
static_assert(sizeof(FVGSSplatCluster) == 48, "Cluster stride must match the shader layout");

class FVGSSplatCullClustersCS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FVGSSplatCullClustersCS);
	SHADER_USE_PARAMETER_STRUCT(FVGSSplatCullClustersCS, FGlobalShader);

	// Permutations
	using FPermutationDomain = TShaderPermutationDomain<>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		// Scene data
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)

		// Transform data
		SHADER_PARAMETER(FMatrix44f, LocalToWorld)
		SHADER_PARAMETER(FMatrix44f, TileWorldToClip)
		SHADER_PARAMETER(FMatrix44f, TileViewToClip)

		// Cluster data
		SHADER_PARAMETER(uint32, EnableFrustumCulling)
		SHADER_PARAMETER(uint32, NumSplats)
		SHADER_PARAMETER(uint32, SplatIndexOffset)
		SHADER_PARAMETER(uint32, NumClusters)
		SHADER_PARAMETER(uint32, SplatCapacity)
		SHADER_PARAMETER(float, PointScaleFactor)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<FVGSSplatCluster>, ClusterBuffer)

		// Tile data
		SHADER_PARAMETER(uint32, EnableTile)
		SHADER_PARAMETER(float, TileScaleBound)

		// LOD data
		SHADER_PARAMETER(int32, LOD)
		SHADER_PARAMETER(float, ErrorThreshold)

		// Output
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, RWClusterOutputBuffer)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, RWClusterCount)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, RWReservedSplatCount)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, RWRenderOverflow)
	END_SHADER_PARAMETER_STRUCT()

	static int32 GetThreadGroupSize1D() { return 64; }

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("THREADGROUP_SIZE_1D"), GetThreadGroupSize1D());

		// Unconditional, unlike the shading pass this has no non-compacting path to opt out of
		if (PlatformSupportsWaveOps(Parameters.Platform))
		{
			OutEnvironment.SetDefine(TEXT("GAUSSIAN_SPLAT_USE_WAVE_OPS"), 1);
			OutEnvironment.CompilerFlags.Add(CFLAG_WaveOperations);
		}
	}
};

IMPLEMENT_GLOBAL_SHADER(FVGSSplatCullClustersCS, "/Plugin/VGS/Private/SplatRenderer/VGSSplatCullClusters.usf", "MainCS", SF_Compute);

class FVGSSplatShadeIndirectArgsCS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FVGSSplatShadeIndirectArgsCS);
	SHADER_USE_PARAMETER_STRUCT(FVGSSplatShadeIndirectArgsCS, FGlobalShader);

	using FPermutationDomain = TShaderPermutationDomain<>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, ClusterCountBuffer)
		SHADER_PARAMETER(FUintVector2, DimensionLimit)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, RWShadeIndirectArgs)
	END_SHADER_PARAMETER_STRUCT()
};

IMPLEMENT_GLOBAL_SHADER(FVGSSplatShadeIndirectArgsCS, "/Plugin/VGS/Private/SplatRenderer/VGSSplatShadeIndirectArgs.usf", "MainCS", SF_Compute);

// VGS CHANGE: tile rendering draws every proxy into one shared target, so what the composite
// does for a proxy drawn alone (VGSSplatInverseToneCurvePostBlend.usf: the grade, the inverse
// tone curve, the intensity) is done to each splat's colour when it is shaded instead.
// TileColorMode 0 is a proxy drawn alone (none of this); 1 a shared target in sRGB-encoded
// values, for captures that blend in sRGB values (VGSEncodeColor, VGSSplatGrade.ush); 2 a
// shared target in linear values, when every proxy blends in linear light, as Epic's.
BEGIN_SHADER_PARAMETER_STRUCT(FVGSSplatTileColorParameters, )
	SHADER_PARAMETER(uint32, TileColorMode)
	SHADER_PARAMETER(float, Intensity)
	SHADER_PARAMETER(FVector3f, Grade)
	SHADER_PARAMETER(FVector3f, Tint)
	SHADER_PARAMETER(uint32, GradeActive)
	SHADER_PARAMETER(uint32, TileInverseToneCurve)
	SHADER_PARAMETER_TEXTURE(Texture3D, InverseToneCurveLUT)
	SHADER_PARAMETER_SAMPLER(SamplerState, InverseToneCurveLUTSampler)
	SHADER_PARAMETER(float, InverseToneCurveStrength)
	SHADER_PARAMETER(float, InverseToneCurveLUTEdge)
END_SHADER_PARAMETER_STRUCT()

class FShadeVGSSplatCS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FShadeVGSSplatCS);
	SHADER_USE_PARAMETER_STRUCT(FShadeVGSSplatCS, FGlobalShader);

	// Permutations
	class FShaderDebug : SHADER_PERMUTATION_BOOL("SHADER_DEBUG");
	class FSHDegree : SHADER_PERMUTATION_INT ("SH_DEGREE", 4);
	using FPermutationDomain = TShaderPermutationDomain<FShaderDebug, FSHDegree>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		// Scene data
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
		// Need private dependency on the Renderer module in your Build.cs:
		// PrivateDependencyModuleNames.Add("Renderer");
		// SHADER_PARAMETER_STRUCT_INCLUDE(FSceneTextureParameters, SceneTextures)

		// Debug pipeline configurations require FShaderDebug=1
		SHADER_PARAMETER(uint32, DebugGpuDrivenPipeline)
		SHADER_PARAMETER(uint32, DebugFrustumCull)
		SHADER_PARAMETER(uint32, DebugWriteSortKeys)

		// Transform data
		SHADER_PARAMETER(FMatrix44f, LocalToWorld)
		SHADER_PARAMETER(FMatrix44f, WorldToLocal)

		// Buffer data
		SHADER_PARAMETER(uint32, EnableTile)
		SHADER_PARAMETER(FVector4f, TilePixelRect)
		SHADER_PARAMETER(FUintVector2, TileSortKeys)
		SHADER_PARAMETER(uint32, NumSplats)
		SHADER_PARAMETER(uint32, SplatIndexOffset)
		SHADER_PARAMETER_RDG_BUFFER_SRV(ByteAddressBuffer, VGSSplatBuffer)

		// Cluster dispatch
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<FVGSSplatCluster>, ClusterBuffer)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, ClusterIndexBuffer)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, ClusterCountBuffer)
		RDG_BUFFER_ACCESS(IndirectArgs, ERHIAccess::IndirectArgs)

		// Compression
		SHADER_PARAMETER(uint32, BufferFormat)
		SHADER_PARAMETER(uint32, BufferStride)
		SHADER_PARAMETER(FVector3f, ScaleScale)
		SHADER_PARAMETER(FVector3f, ScaleBias)
		SHADER_PARAMETER(FVector3f, SHScale)
		SHADER_PARAMETER(FVector3f, SHBias)
		SHADER_PARAMETER(FVector4f, ColorScale)
		SHADER_PARAMETER(FVector4f, ColorBias)

		// Spherical harmonics
		SHADER_PARAMETER(uint32, SHCoordinateSpace)
		SHADER_PARAMETER(uint32, BlendInSRGB) // VGS CHANGE
		SHADER_PARAMETER(uint32, Antialiased) // VGS CHANGE: opacity compensation for the dilation

		// VGS CHANGE: a lit proxy's normals (VGSSplatShading.usf, VGSShadedNormal)
		SHADER_PARAMETER(uint32, Lit)
		SHADER_PARAMETER(uint32, HasNormals)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, NormalBuffer)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, RWShadedNormalBuffer)
		SHADER_PARAMETER_RDG_BUFFER_SRV(ByteAddressBuffer, PreviousSplats)
		SHADER_PARAMETER(FMatrix44f, PreviousLocalToWorld)
		SHADER_PARAMETER(uint32, MotionHistoryValid)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<float2>, RWShadedMotionBuffer)
		SHADER_PARAMETER_STRUCT_INCLUDE(FVGSSplatTileColorParameters, TileColor) // VGS CHANGE

		// Per-component overrides
		SHADER_PARAMETER(float, PointScaleFactor)
		SHADER_PARAMETER(float, OpacityScale)

		SHADER_PARAMETER(float, OpacityThreshold)
		SHADER_PARAMETER(float, CovarianceScale)

		// Output
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<FPackedShadedVGSSplatData>, RWShadedVGSSplatBuffer)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, RWSplatCount)

		// Optional sort-key data
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, RWSortKeys)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, RWSortValues)
		SHADER_PARAMETER(uint32, SortKeyFrontToBack)
		SHADER_PARAMETER(uint32, SortKeyBits)
	END_SHADER_PARAMETER_STRUCT()

	static int32 GetThreadGroupSize1D() { return 64; }

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("THREADGROUP_SIZE_1D"), GetThreadGroupSize1D());

		if (PlatformSupportsWaveOps(Parameters.Platform))
		{
			OutEnvironment.SetDefine(TEXT("GAUSSIAN_SPLAT_USE_WAVE_OPS"), 1);
			OutEnvironment.CompilerFlags.Add(CFLAG_WaveOperations);
		}
	}
};

IMPLEMENT_GLOBAL_SHADER(FShadeVGSSplatCS, "/Plugin/VGS/Private/SplatRenderer/VGSSplatShading.usf", "MainCS", SF_Compute);

// VGS CHANGE: see FVGSSplatTileColorParameters.
static void SetTileColorParameters(FVGSSplatTileColorParameters& Out, uint32 ColorMode, const FVGSSplatRenderProxy& Proxy, FRHITexture* LUT)
{
	const FVector3f One(1.0f, 1.0f, 1.0f);
	const bool bLUT = ColorMode != 0u && LUT != nullptr && Proxy.InverseToneCurveStrength > 0.0f;
	Out.TileColorMode = ColorMode;
	Out.Intensity = Proxy.Intensity;
	Out.Grade = Proxy.Grade;
	Out.Tint = Proxy.Tint;
	Out.GradeActive = (Proxy.Grade.Equals(One, 1e-4f) && Proxy.Tint.Equals(One, 1e-4f)) ? 0u : 1u;
	Out.TileInverseToneCurve = bLUT ? 1u : 0u;
	Out.InverseToneCurveLUT = bLUT ? LUT : GBlackVolumeTexture->TextureRHI.GetReference();
	Out.InverseToneCurveLUTSampler = TStaticSamplerState<SF_Trilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
	Out.InverseToneCurveStrength = bLUT ? Proxy.InverseToneCurveStrength : 0.0f;
	Out.InverseToneCurveLUTEdge = bLUT ? float(LUT->GetSizeX()) : 1.0f;
}

// Applies the inverse tone curve to the splat scratch, then composites onto SceneColor
// via ROP premultiplied alpha-over with transmittance carried in .a to match UE
// SceneColor convention.
class FVGSSplatInverseToneCurvePostBlendPS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FVGSSplatInverseToneCurvePostBlendPS);
	SHADER_USE_PARAMETER_STRUCT(FVGSSplatInverseToneCurvePostBlendPS, FGlobalShader);

	class FApplyInverseToneCurve : SHADER_PERMUTATION_BOOL("APPLY_INVERSE_TONE_CURVE");
	using FPermutationDomain = TShaderPermutationDomain<FApplyInverseToneCurve>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
		SHADER_PARAMETER_STRUCT(FScreenPassTextureInput, SplatColor)
		SHADER_PARAMETER_TEXTURE(Texture3D, InverseToneCurveLUT)
		SHADER_PARAMETER_SAMPLER(SamplerState, InverseToneCurveLUTSampler)
		SHADER_PARAMETER(FScreenTransform, SvPositionToInputTextureUV)
		SHADER_PARAMETER(float, Strength)
		SHADER_PARAMETER(float, InverseToneCurveLUTEdge)
		SHADER_PARAMETER(float, Intensity) // VGS CHANGE
		SHADER_PARAMETER(uint32, BlendInSRGB) // VGS CHANGE
		SHADER_PARAMETER(FVector3f, Grade) // VGS CHANGE
		SHADER_PARAMETER(FVector3f, Tint) // VGS CHANGE
		SHADER_PARAMETER(uint32, GradeActive) // VGS CHANGE
		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()
};

IMPLEMENT_GLOBAL_SHADER(FVGSSplatInverseToneCurvePostBlendPS, "/Plugin/VGS/Private/SplatRenderer/VGSSplatInverseToneCurvePostBlend.usf", "MainPS", SF_Pixel);

struct FTileCountDebugData
{
	FIntPoint Tile0;
	FIntPoint Tile1;
};

class FTileCountVGSSplatCS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FTileCountVGSSplatCS);
	SHADER_USE_PARAMETER_STRUCT(FTileCountVGSSplatCS, FGlobalShader);

	// Permutations
	class FShaderDebug : SHADER_PERMUTATION_BOOL("SHADER_DEBUG");
	using FPermutationDomain = TShaderPermutationDomain<FShaderDebug>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)

		SHADER_PARAMETER(uint32, NumSplats)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<FShadedVGSSplatData>, ShadedVGSSplatBuffer)

		SHADER_PARAMETER(FIntPoint, TileSize)
		SHADER_PARAMETER(FIntPoint, TileDimension)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, RWTileCountBuffer)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, RWMinDepthPerTileBuffer)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, RWMaxDepthPerTileBuffer)

		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<FTileCountDebugData>, RWTileDebugBuffer)
	END_SHADER_PARAMETER_STRUCT()

	static int32 GetThreadGroupSize1D() { return 64; }

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return PlatformSupportsSoftwareRasterization(Parameters.Platform);
	}

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("THREADGROUP_SIZE_1D"), GetThreadGroupSize1D());
	}
};

IMPLEMENT_GLOBAL_SHADER(FTileCountVGSSplatCS, "/Plugin/VGS/Private/SplatRenderer/VGSSplatTileCount.usf", "MainCS", SF_Compute);

class FPrefixSumVGSSplatCS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FPrefixSumVGSSplatCS);
	SHADER_USE_PARAMETER_STRUCT(FPrefixSumVGSSplatCS, FGlobalShader);

	// Permutations
	using FPermutationDomain = TShaderPermutationDomain<>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER(uint32, NumItems)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, ItemBuffer)

		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, RWPrefixSumBuffer)
	END_SHADER_PARAMETER_STRUCT()

	static int32 GetThreadGroupSize1D() { return 1024; }

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return PlatformSupportsSoftwareRasterization(Parameters.Platform)
			&& PlatformSupportsThreadGroupSize(Parameters.Platform, GetThreadGroupSize1D());
	}

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("THREADGROUP_SIZE_1D"), GetThreadGroupSize1D());
		OutEnvironment.SetDefine(TEXT("NUM_THREADS_PER_GROUP"), GetThreadGroupSize1D());
	}
};

IMPLEMENT_GLOBAL_SHADER(FPrefixSumVGSSplatCS, "/Plugin/VGS/Private/SplatRenderer/VGSSplatPrefixSum.usf", "MainCS", SF_Compute);

class FFillSplatIndexListVGSSplatCS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FFillSplatIndexListVGSSplatCS);
	SHADER_USE_PARAMETER_STRUCT(FFillSplatIndexListVGSSplatCS, FGlobalShader);

	// Permutations
	using FPermutationDomain = TShaderPermutationDomain<>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)

		// Splat data
		SHADER_PARAMETER(uint32, NumSplats)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<FShadedVGSSplatData>, ShadedVGSSplatBuffer)

		SHADER_PARAMETER(FIntPoint, TileSize)
		SHADER_PARAMETER(FIntPoint, TileDimension)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, SplatOffsetPerTileBuffer)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, MinDepthPerTileBuffer)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, MaxDepthPerTileBuffer)

		// Output
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, RWNumSplatsPerTileBuffer)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, RWSortKeyBuffer)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, RWSplatIndexBuffer)
	END_SHADER_PARAMETER_STRUCT()

	static int32 GetThreadGroupSize1D() { return 64; }

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return PlatformSupportsSoftwareRasterization(Parameters.Platform);
	}

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("THREADGROUP_SIZE_1D"), GetThreadGroupSize1D());
	}
};

IMPLEMENT_GLOBAL_SHADER(FFillSplatIndexListVGSSplatCS, "/Plugin/VGS/Private/SplatRenderer/VGSSplatFillSplatIndexBuffer.usf", "MainCS", SF_Compute);

class FVGSSplatDrawIndirectArgsCS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FVGSSplatDrawIndirectArgsCS);
	SHADER_USE_PARAMETER_STRUCT(FVGSSplatDrawIndirectArgsCS, FGlobalShader);

	using FPermutationDomain = TShaderPermutationDomain<>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, SplatCountBuffer)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, RenderOverflow)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, RWDrawIndirectArgs)
		SHADER_PARAMETER_STRUCT_INCLUDE(FVGSSplatStatsParameters, Stats)
	END_SHADER_PARAMETER_STRUCT()
};

IMPLEMENT_GLOBAL_SHADER(FVGSSplatDrawIndirectArgsCS, "/Plugin/VGS/Private/SplatRenderer/VGSSplatDrawIndirectArgs.usf", "MainCS", SF_Compute);

BEGIN_SHADER_PARAMETER_STRUCT(FGPUSortPassParameters, )
	SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, RemoteKeySRVs0)
	SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, RemoteKeySRVs1)
	SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, RemoteKeyUAVs0)
	SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, RemoteKeyUAVs1)

	SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, RemoteValueSRVs0)
	SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, RemoteValueSRVs1)
	SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, RemoteValueUAVs0)
	SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, RemoteValueUAVs1)

	// Bound only on the indirect path (SortGPUBuffersIndirect); left null for the direct path.
	SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, SplatCountSRV)
END_SHADER_PARAMETER_STRUCT()

class FRasterizeVGSSplatCS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FRasterizeVGSSplatCS);
	SHADER_USE_PARAMETER_STRUCT(FRasterizeVGSSplatCS, FGlobalShader);

	// Permutations
	using FPermutationDomain = TShaderPermutationDomain<>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		// Scene data
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
		// Need private dependency on the Renderer module in your Build.cs:
		// PrivateDependencyModuleNames.Add("Renderer");
		// SHADER_PARAMETER_STRUCT_INCLUDE(FSceneTextureParameters, SceneTextures)

		// Splat data
		SHADER_PARAMETER(uint32, NumSplats)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<FShadedVGSSplatData>, ShadedVGSSplatBuffer)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint32>, SortedIndexBuffer)
		SHADER_PARAMETER(FVector3f, FalloffParameters)

		// Output
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, RWColorTexture)
	END_SHADER_PARAMETER_STRUCT()

	static int32 GetThreadGroupSize2D() { return 8; }

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return PlatformSupportsSoftwareRasterization(Parameters.Platform);
	}

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("THREADGROUP_SIZE_2D"), GetThreadGroupSize2D());
		OutEnvironment.CompilerFlags.Add(CFLAG_AllowTypedUAVLoads);
	}
};

IMPLEMENT_GLOBAL_SHADER(FRasterizeVGSSplatCS, "/Plugin/VGS/Private/SplatRenderer/VGSSplatRasterization.usf", "MainCS", SF_Compute);

class FTileRasterizeVGSSplatCS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FTileRasterizeVGSSplatCS);
	SHADER_USE_PARAMETER_STRUCT(FTileRasterizeVGSSplatCS, FGlobalShader);

	// Permutations
	using FPermutationDomain = TShaderPermutationDomain<>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		// Scene data
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
		// Need private dependency on the Renderer module in your Build.cs:
		// PrivateDependencyModuleNames.Add("Renderer");
		// SHADER_PARAMETER_STRUCT_INCLUDE(FSceneTextureParameters, SceneTextures)

		// Splat data
		SHADER_PARAMETER(uint32, NumSplats)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<FShadedVGSSplatData>, ShadedVGSSplatBuffer)

		SHADER_PARAMETER(FIntPoint, TileSize)
		SHADER_PARAMETER(FIntPoint, TileDimension)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, NumSplatsPerTileBuffer)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, SplatOffsetPerTileBuffer)

		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, SplatIndexBuffer)
		SHADER_PARAMETER(FVector3f, FalloffParameters)

		// Output
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2D<float4>, RWColorTexture)
	END_SHADER_PARAMETER_STRUCT()

	static int32 GetThreadGroupSize2D() { return 8; }

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return PlatformSupportsSoftwareRasterization(Parameters.Platform);
	}

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("THREADGROUP_SIZE_2D"), GetThreadGroupSize2D());
		OutEnvironment.CompilerFlags.Add(CFLAG_AllowTypedUAVLoads);
	}
};

IMPLEMENT_GLOBAL_SHADER(FTileRasterizeVGSSplatCS, "/Plugin/VGS/Private/SplatRenderer/VGSSplatTileRasterize.usf", "MainCS", SF_Compute);

class FGatherShadedVGSSplatCS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FGatherShadedVGSSplatCS);
	SHADER_USE_PARAMETER_STRUCT(FGatherShadedVGSSplatCS, FGlobalShader);

	class FGpuDrivenPipeline : SHADER_PERMUTATION_BOOL("GAUSSIAN_SPLAT_GPU_DRIVEN_PIPELINE");
	class FVertexAttributeFetch : SHADER_PERMUTATION_BOOL("GAUSSIAN_SPLAT_VERTEX_ATTRIBUTE_FETCH");
	using FPermutationDomain = TShaderPermutationDomain<FGpuDrivenPipeline, FVertexAttributeFetch>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)

		SHADER_PARAMETER(uint32, NumSplats)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<FShadedVGSSplatData>, ShadedVGSSplatBuffer)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, SortedIndexBuffer)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, SplatCountBuffer)

		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<FPackedShadedVGSSplatData>, RWGatheredShadedVGSSplatBuffer)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWBuffer<uint>, RWGatheredShadedVGSSplatVertexBuffer)
	END_SHADER_PARAMETER_STRUCT()

	static int32 GetThreadGroupSize1D() { return 64; }

	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("THREADGROUP_SIZE_1D"), GetThreadGroupSize1D());
	}
};

IMPLEMENT_GLOBAL_SHADER(FGatherShadedVGSSplatCS, "/Plugin/VGS/Private/SplatRenderer/VGSSplatGatherShadedSplats.usf", "MainCS", SF_Compute);

class FHardwareRasterizeVGSSplatVS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FHardwareRasterizeVGSSplatVS);
	SHADER_USE_PARAMETER_STRUCT(FHardwareRasterizeVGSSplatVS, FGlobalShader);

	class FGatherShadedSplats : SHADER_PERMUTATION_BOOL("GAUSSIAN_SPLAT_GATHER_SHADED_SPLATS");
	class FVertexAttributeFetch : SHADER_PERMUTATION_BOOL("GAUSSIAN_SPLAT_VERTEX_ATTRIBUTE_FETCH");
	class FLit : SHADER_PERMUTATION_BOOL("VGS_LIT"); // VGS CHANGE
	using FPermutationDomain = TShaderPermutationDomain<FGatherShadedSplats, FVertexAttributeFetch, FLit>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<FShadedVGSSplatData>, ShadedVGSSplatBuffer)
		SHADER_PARAMETER_RDG_BUFFER_SRV(Buffer<uint>, SortedIndexBuffer)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, ShadedNormalBuffer) // VGS CHANGE
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float2>, ShadedMotionBuffer)
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		const FPermutationDomain PermutationVector(Parameters.PermutationId);

		// VGS CHANGE: a lit proxy reads its normals by record, so its records stay in place.
		if (PermutationVector.Get<FLit>() && (PermutationVector.Get<FGatherShadedSplats>() || PermutationVector.Get<FVertexAttributeFetch>()))
		{
			return false;
		}

		if (PermutationVector.Get<FVertexAttributeFetch>() && !PermutationVector.Get<FGatherShadedSplats>())
		{
			return false;
		}

		if (!FDataDrivenShaderPlatformInfo::GetSupportsVertexShaderSRVs(Parameters.Platform)
			&& !PermutationVector.Get<FVertexAttributeFetch>())
		{
			return false;
		}

		return true;
	}
};

class FHardwareRasterizeVGSSplatPS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FHardwareRasterizeVGSSplatPS);
	SHADER_USE_PARAMETER_STRUCT(FHardwareRasterizeVGSSplatPS, FGlobalShader);

	class FWriteStochasticDepth : SHADER_PERMUTATION_BOOL("WRITE_STOCHASTIC_DEPTH");
	class FWriteVelocity : SHADER_PERMUTATION_BOOL("WRITE_VELOCITY");
	class FUseBlueNoise : SHADER_PERMUTATION_BOOL("USE_BLUE_NOISE");
	class FWriteExpectedDepth : SHADER_PERMUTATION_BOOL("WRITE_EXPECTED_DEPTH");
	class FSuperSample : SHADER_PERMUTATION_BOOL("GAUSSIAN_SPLAT_SUPERSAMPLE");
	class FLit : SHADER_PERMUTATION_BOOL("VGS_LIT"); // VGS CHANGE
	using FPermutationDomain = TShaderPermutationDomain<FWriteStochasticDepth, FWriteVelocity, FUseBlueNoise, FWriteExpectedDepth, FSuperSample, FLit>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
		SHADER_PARAMETER_STRUCT_REF(FBlueNoise, BlueNoise)
		SHADER_PARAMETER(float, OpacityThreshold)
		SHADER_PARAMETER(float, ExpectedDepthScale)
		SHADER_PARAMETER(FVector3f, FalloffParameters)
		SHADER_PARAMETER(int32, SuperSampleGrid)
		SHADER_PARAMETER(uint32, StochasticSeedOffset)
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		const FPermutationDomain PermutationVector(Parameters.PermutationId);
		// Stochastic depth needs per-render-target blend state
		if (PermutationVector.Get<FWriteStochasticDepth>() && !PlatformSupportsStochasticDepth(Parameters.Platform))
		{
			return false;
		}
		// Blue Noise is only conditionally used when stochastic depth is also active
		if (!PermutationVector.Get<FWriteStochasticDepth>() && PermutationVector.Get<FUseBlueNoise>())
		{
			return false;
		}
		if (PermutationVector.Get<FWriteStochasticDepth>() && PermutationVector.Get<FWriteVelocity>())
		{
			return false;
		}
		if (PermutationVector.Get<FWriteExpectedDepth>() &&
			(PermutationVector.Get<FWriteStochasticDepth>() || PermutationVector.Get<FWriteVelocity>() || PermutationVector.Get<FUseBlueNoise>()))
		{
			return false;
		}
		// VGS CHANGE: a lit proxy accumulates its normals beside the expected depth, at full resolution.
		if (PermutationVector.Get<FLit>() && (!PermutationVector.Get<FWriteExpectedDepth>() || PermutationVector.Get<FSuperSample>()))
		{
			return false;
		}
		return true;
	}
};

BEGIN_SHADER_PARAMETER_STRUCT(FHardwareRasterizeVGSSplatPassParameters, )
	SHADER_PARAMETER_STRUCT_INCLUDE(FHardwareRasterizeVGSSplatVS::FParameters, VS)
	SHADER_PARAMETER_STRUCT_INCLUDE(FHardwareRasterizeVGSSplatPS::FParameters, PS)
	RDG_BUFFER_ACCESS(DrawIndirectArgs, ERHIAccess::IndirectArgs)
	RDG_BUFFER_ACCESS(GatheredSplatVertexBuffer, ERHIAccess::VertexOrIndexBuffer)
	RENDER_TARGET_BINDING_SLOTS()
END_SHADER_PARAMETER_STRUCT()

IMPLEMENT_GLOBAL_SHADER(FHardwareRasterizeVGSSplatVS, "/Plugin/VGS/Private/SplatRenderer/VGSSplatHardwareRasterize.usf", "MainVS", SF_Vertex);
IMPLEMENT_GLOBAL_SHADER(FHardwareRasterizeVGSSplatPS, "/Plugin/VGS/Private/SplatRenderer/VGSSplatHardwareRasterize.usf", "MainPS", SF_Pixel);

// Resolves the stochastic splat-depth target into scene depth (writes SV_Depth).
class FVGSSplatResolveDepthPS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FVGSSplatResolveDepthPS);
	SHADER_USE_PARAMETER_STRUCT(FVGSSplatResolveDepthPS, FGlobalShader);

	class FWriteVelocity : SHADER_PERMUTATION_BOOL("WRITE_VELOCITY");
	using FPermutationDomain = TShaderPermutationDomain<FWriteVelocity>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float>, DepthTexture)
		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return PlatformSupportsStochasticDepth(Parameters.Platform);
	}
};

IMPLEMENT_GLOBAL_SHADER(FVGSSplatResolveDepthPS, "/Plugin/VGS/Private/SplatRenderer/VGSSplatHardwareRasterize.usf", "MainPS_ResolveDepth", SF_Pixel);

class FVGSSplatExpectedDepthPS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FVGSSplatExpectedDepthPS);
	SHADER_USE_PARAMETER_STRUCT(FVGSSplatExpectedDepthPS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, DepthMomentsTexture)
		SHADER_PARAMETER(float, ExpectedDepthScale)
		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()
};

IMPLEMENT_GLOBAL_SHADER(FVGSSplatExpectedDepthPS, "/Plugin/VGS/Private/SplatRenderer/VGSSplatHardwareRasterize.usf", "MainPS_ExpectedDepth", SF_Pixel);

// VGS CHANGE: writes a lit proxy into the GBuffer (VGSSplatGBuffer.usf).
static TAutoConsoleVariable<int32> CVarVGSSplatLitDither(
	TEXT("r.VGSSplat.Lit.Dither"),
	0,
	TEXT("Lit captures: where splats only partly cover a pixel, write it where they cover half or more (0, default); or at random as much as they cover (1),") LINE_TERMINATOR
	TEXT("for temporal anti-aliasing to smooth. TSR does not smooth it away (2026-11-11, UE 5.9): edges and faint splats stay speckled."),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<float> CVarVGSSplatLitMinCoverage(
	TEXT("r.VGSSplat.Lit.MinCoverage"),
	0.02f,
	TEXT("Lit captures: pixels the splats cover less than this are never written."),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<int32> CVarVGSSplatLitEdgeVelocity(
	TEXT("r.VGSSplat.Lit.EdgeVelocity"),
	1,
	TEXT("Lit captures: 1 (default) writes the capture's motion also where it covers a pixel too little to be written (edges, hair), so that motion blur does not pull what is behind into it; 0 only where it is written."),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<float> CVarVGSSplatLitNormalSmoothing(
	TEXT("r.VGSSplat.Lit.NormalSmoothing"),
	-1.0f,
	TEXT("Lit captures: overrides every capture's Normal Smoothing, in cm (0 off); below 0 (default) each capture's own."),
	ECVF_RenderThreadSafe);

// VGS: which neighbours the normal is averaged with (VGSSplatGBuffer.usf, VGSSmoothedViewNormal).
// Measured on andreavictor (docs: vgs_lighting_shadows_review.md): 2 smooths flat parts as much
// as 0 and changes folds and an arm over the torso half as much; the plane modes are noisier.
static TAutoConsoleVariable<int32> CVarVGSSplatLitSmoothingMode(
	TEXT("r.VGSSplat.Lit.NormalSmoothing.Mode"),
	2,
	TEXT("Lit splats, the neighbours the normal is averaged with: 0 those at about the pixel's depth; 1 those near the pixel's local plane (the depth's slope); 2 (default) as 0, and the more alike their normal the more they count (an arm and the torso behind it differ); 3 as 1 and 2."),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<float> CVarVGSSplatLitSmoothingTolerance(
	TEXT("r.VGSSplat.Lit.NormalSmoothing.Tolerance"),
	0.015f,
	TEXT("Lit splats: how far from the pixel's depth (or plane) a neighbour may lie and still count, as a share of the distance, plus the Bias."),
	ECVF_RenderThreadSafe);

static TAutoConsoleVariable<float> CVarVGSSplatLitSmoothingBias(
	TEXT("r.VGSSplat.Lit.NormalSmoothing.Bias"),
	0.5f,
	TEXT("Lit splats: the part of the normal smoothing's tolerance that does not grow with distance, in cm."),
	ECVF_RenderThreadSafe);

class FVGSSplatMixPS : public FGlobalShader
{
 DECLARE_GLOBAL_SHADER(FVGSSplatMixPS);
 SHADER_USE_PARAMETER_STRUCT(FVGSSplatMixPS, FGlobalShader);
 BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
  SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, MixReference)
  SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float>, MixDepth)
  SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float>, SceneDepth)
  RENDER_TARGET_BINDING_SLOTS()
 END_SHADER_PARAMETER_STRUCT()
};
IMPLEMENT_GLOBAL_SHADER(FVGSSplatMixPS, "/Plugin/VGS/Private/SplatRenderer/VGSSplatMix.usf", "MainPS", SF_Pixel);

void VGSSplat::BlendSelfIllumination(FRDGBuilder& GraphBuilder, const FSceneView& View, FRDGTextureRef SceneColor, FRDGTextureRef SceneDepth, FRDGTextureRef Reference, FRDGTextureRef ReferenceDepth)
{
 auto* Params = GraphBuilder.AllocParameters<FVGSSplatMixPS::FParameters>();
 Params->MixReference = Reference;
 Params->MixDepth = ReferenceDepth;
 Params->SceneDepth = SceneDepth;
 Params->RenderTargets[0] = FRenderTargetBinding(SceneColor, ERenderTargetLoadAction::ELoad);
 TShaderMapRef<FVGSSplatMixPS> Shader(GetGlobalShaderMap(View.GetShaderPlatform()));
 FPixelShaderUtils::AddFullscreenPass(GraphBuilder, GetGlobalShaderMap(View.GetShaderPlatform()),
  RDG_EVENT_NAME("VGSSplat.SelfIlluminationMix"), Shader, Params, static_cast<const FViewInfo&>(View).ViewRect,
  TStaticBlendState<CW_RGB, BO_Add, BF_SourceAlpha, BF_InverseSourceAlpha>::GetRHI());
}

class FVGSSplatGBufferPS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FVGSSplatGBufferPS);
	SHADER_USE_PARAMETER_STRUCT(FVGSSplatGBufferPS, FGlobalShader);
	class FWriteMix : SHADER_PERMUTATION_BOOL("VGS_WRITE_MIX");
	using FPermutationDomain = TShaderPermutationDomain<FWriteMix>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, SplatColorTexture)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, DepthMomentsTexture)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, NormalZTexture)
		SHADER_PARAMETER(float, ExpectedDepthScale)
		SHADER_PARAMETER(uint32, SmoothingMode)
		SHADER_PARAMETER(float, SmoothingTolerance)
		SHADER_PARAMETER(float, SmoothingBias)
		SHADER_PARAMETER(uint32, BlendInSRGB)
		SHADER_PARAMETER(float, SelfIllumination)
		SHADER_PARAMETER(float, Intensity)
		SHADER_PARAMETER(float, Roughness)
		SHADER_PARAMETER(float, Specular)
		SHADER_PARAMETER(float, MinCoverage)
		SHADER_PARAMETER(uint32, Dither)
		SHADER_PARAMETER(float, NormalSmoothing)
		SHADER_PARAMETER(FVector3f, Grade)
		SHADER_PARAMETER(FVector3f, Tint)
		SHADER_PARAMETER(uint32, GradeActive)
		// The self-illuminated part's inverse tone curve, as a Self-illumination capture's.
		SHADER_PARAMETER_TEXTURE(Texture3D, InverseToneCurveLUT)
		SHADER_PARAMETER_SAMPLER(SamplerState, InverseToneCurveLUTSampler)
		SHADER_PARAMETER(float, InverseToneCurveStrength)
		SHADER_PARAMETER(float, InverseToneCurveLUTEdge)
		// Substrate's material buffer, when it has its own (not the blendable GBuffer).
		SHADER_PARAMETER(uint32, Deforming)
		SHADER_PARAMETER_RDG_TEXTURE_UAV(RWTexture2DArray<uint>, MaterialTextureArrayUAV)
		SHADER_PARAMETER(uint32, MaxBytesPerPixel)
		SHADER_PARAMETER(uint32, bRoughDiffuse)
		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
	}
	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("SUBSTRATE_INLINE_SHADING"), 1); // as the engine's debug probes
	}
};

IMPLEMENT_GLOBAL_SHADER(FVGSSplatGBufferPS, "/Plugin/VGS/Private/SplatRenderer/VGSSplatGBuffer.usf", "MainPS", SF_Pixel);

// VGS CHANGE: the capture's motion where it covers a pixel too little to be written (EdgeVelocityPS).
class FVGSSplatEdgeVelocityPS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FVGSSplatEdgeVelocityPS);
	SHADER_USE_PARAMETER_STRUCT(FVGSSplatEdgeVelocityPS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, SplatColorTexture)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, DepthMomentsTexture)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, NormalZTexture)
		SHADER_PARAMETER(float, ExpectedDepthScale)
		SHADER_PARAMETER(float, MinCoverage)
		SHADER_PARAMETER(uint32, Dither)
		SHADER_PARAMETER(uint32, Deforming)
		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return IsFeatureLevelSupported(Parameters.Platform, ERHIFeatureLevel::SM5);
	}
	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment)
	{
		FGlobalShader::ModifyCompilationEnvironment(Parameters, OutEnvironment);
		OutEnvironment.SetDefine(TEXT("SUBSTRATE_INLINE_SHADING"), 1); // the same file as FVGSSplatGBufferPS
	}
};

IMPLEMENT_GLOBAL_SHADER(FVGSSplatEdgeVelocityPS, "/Plugin/VGS/Private/SplatRenderer/VGSSplatGBuffer.usf", "EdgeVelocityPS", SF_Pixel);

class FVGSSplatResolveVelocityPS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FVGSSplatResolveVelocityPS);
	SHADER_USE_PARAMETER_STRUCT(FVGSSplatResolveVelocityPS, FGlobalShader);

	class FUseBlueNoise : SHADER_PERMUTATION_BOOL("USE_BLUE_NOISE");
	using FPermutationDomain = TShaderPermutationDomain<FUseBlueNoise>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
		SHADER_PARAMETER_STRUCT_REF(FBlueNoise, BlueNoise)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float4>, DepthMomentsTexture)
		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()
};

IMPLEMENT_GLOBAL_SHADER(FVGSSplatResolveVelocityPS, "/Plugin/VGS/Private/SplatRenderer/VGSSplatHardwareRasterize.usf", "MainPS_ResolveVelocity", SF_Pixel);

class FVGSSplatDownsampleDepthPS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FVGSSplatDownsampleDepthPS);
	SHADER_USE_PARAMETER_STRUCT(FVGSSplatDownsampleDepthPS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float>, SceneDepthTexture)
		SHADER_PARAMETER(FScreenTransform, SvPositionToSourcePixel)
		SHADER_PARAMETER(FIntPoint, SourcePixelMax)
		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()
};

IMPLEMENT_GLOBAL_SHADER(FVGSSplatDownsampleDepthPS, "/Plugin/VGS/Private/SplatRenderer/VGSSplatDownsample.usf", "MainPS_DownsampleDepth", SF_Pixel);

class FVGSSplatUpsampleDepthPS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FVGSSplatUpsampleDepthPS);
	SHADER_USE_PARAMETER_STRUCT(FVGSSplatUpsampleDepthPS, FGlobalShader);

	class FWriteVelocity : SHADER_PERMUTATION_BOOL("WRITE_VELOCITY");
	using FPermutationDomain = TShaderPermutationDomain<FWriteVelocity>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float>, SplatDepthTexture)
		SHADER_PARAMETER_RDG_TEXTURE(Texture2D<float>, SceneDepthTexture)
		SHADER_PARAMETER(FScreenTransform, SvPositionToDownsampledPixel)
		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()
};

IMPLEMENT_GLOBAL_SHADER(FVGSSplatUpsampleDepthPS, "/Plugin/VGS/Private/SplatRenderer/VGSSplatDownsample.usf", "MainPS_UpsampleDepth", SF_Pixel);

class FVGSSplatHardwareRasterizeStochasticDepthPS : public FGlobalShader
{
	DECLARE_GLOBAL_SHADER(FVGSSplatHardwareRasterizeStochasticDepthPS);
	SHADER_USE_PARAMETER_STRUCT(FVGSSplatHardwareRasterizeStochasticDepthPS, FGlobalShader);

	class FUseBlueNoise : SHADER_PERMUTATION_BOOL("USE_BLUE_NOISE");
	class FWriteVelocity : SHADER_PERMUTATION_BOOL("WRITE_VELOCITY");
	using FPermutationDomain = TShaderPermutationDomain<FUseBlueNoise, FWriteVelocity>;

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_STRUCT_REF(FViewUniformShaderParameters, View)
		SHADER_PARAMETER_STRUCT_REF(FBlueNoise, BlueNoise)
		SHADER_PARAMETER(FVector3f, FalloffParameters)
	END_SHADER_PARAMETER_STRUCT()

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters)
	{
		return PlatformSupportsStochasticDepth(Parameters.Platform);
	}
};

BEGIN_SHADER_PARAMETER_STRUCT(FHardwareRasterizeStochasticDepthPassParameters, )
	SHADER_PARAMETER_STRUCT_INCLUDE(FHardwareRasterizeVGSSplatVS::FParameters, VS)
	SHADER_PARAMETER_STRUCT_INCLUDE(FVGSSplatHardwareRasterizeStochasticDepthPS::FParameters, PS)
	RDG_BUFFER_ACCESS(DrawIndirectArgs, ERHIAccess::IndirectArgs)
	RENDER_TARGET_BINDING_SLOTS()
END_SHADER_PARAMETER_STRUCT()

IMPLEMENT_GLOBAL_SHADER(FVGSSplatHardwareRasterizeStochasticDepthPS, "/Plugin/VGS/Private/SplatRenderer/VGSSplatHardwareRasterize.usf", "MainPS_StochasticDepth", SF_Pixel);

FIntPoint CalcTileDimension(const FIntRect& ViewRect)
{
	FIntPoint TileDimension = FIntPoint(
		FMath::DivideAndRoundUp(ViewRect.Width(), GetTileSize()),
		FMath::DivideAndRoundUp(ViewRect.Height(), GetTileSize())
	);
	return TileDimension;
}

uint32 CalcTiles(const FIntRect& ViewRect)
{
	const int32 TilesX = FMath::DivideAndRoundUp(ViewRect.Width(), GetTileSize());
	const int32 TilesY = FMath::DivideAndRoundUp(ViewRect.Height(), GetTileSize());
	const uint32 NumTiles = TilesX * TilesY;
	return NumTiles;
}

uint64 VGSSplat::FRenderBuffers::GetSizeInBytes() const
{
	uint64 SizeInBytes = 0;
	for (FRDGBufferRef Buffer : {
		ClusterIndices, ClusterCount, ReservedSplatCount, ShadedSplats, SplatCount, SortKeys[0], SortKeys[1], SortValues[0], SortValues[1],
		GatheredSplats, ShadeIndirectArgs, DrawIndirectArgs, Overflow })
	{
		if (Buffer != nullptr)
		{
			SizeInBytes += uint64(Buffer->Desc.BytesPerElement) * Buffer->Desc.NumElements;
		}
	}

	return SizeInBytes;
}

static VGSSplat::FRenderBuffers CreateRenderBuffers(
	FRDGBuilder& GraphBuilder,
	const FSceneView& View,
	const VGSSplat::FRenderContext& Context,
	bool bHardwareRaster,
	FIntPoint RasterExtent
)
{
	VGSSplat::FRenderBuffers Buffers;
	Buffers.Overflow = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), 1), TEXT("VGSSplat.Overflow"));
	Buffers.ClusterIndices = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), Context.ClusterCapacity), TEXT("VGSSplat.ClusterIndexBuffer"));
	Buffers.ClusterCount = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), 1), TEXT("VGSSplat.ClusterCount"));
	Buffers.ReservedSplatCount = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), 1), TEXT("VGSSplat.ReservedSplatCount"));
	Buffers.ShadedSplats = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(FPackedShadedVGSSplatData), Context.SplatCapacity), TEXT("VGSSplat.ShadedBuffer"));
	Buffers.ShadeIndirectArgs = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateIndirectDesc<FRHIDispatchIndirectParameters>(1), TEXT("VGSSplat.ShadeIndirectArgs"));

	if (bHardwareRaster)
	{
		const FRDGBufferDesc SortDesc = FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), Context.SplatCapacity);
		Buffers.SortKeys[0] = GraphBuilder.CreateBuffer(SortDesc, TEXT("VGSSplat.SortKeyBuffer"));
		Buffers.SortValues[0] = GraphBuilder.CreateBuffer(SortDesc, TEXT("VGSSplat.SplatIndexBuffer"));

		if (Context.bGPUDriven)
		{
			Buffers.SortKeys[1] = GraphBuilder.RegisterExternalBuffer(AllocatePooledBuffer(SortDesc, TEXT("VGSSplat.SortKeys1")));
			Buffers.SortValues[1] = GraphBuilder.RegisterExternalBuffer(AllocatePooledBuffer(SortDesc, TEXT("VGSSplat.SortValues1")));
		}
		else
		{
			Buffers.SortKeys[1] = GraphBuilder.CreateBuffer(SortDesc, TEXT("VGSSplat.SortKeys1"));
			Buffers.SortValues[1] = GraphBuilder.CreateBuffer(SortDesc, TEXT("VGSSplat.SortValues1"));
		}

		const bool bVertexAttributeFetch = IsVertexAttributeFetchEnabled(View.GetShaderPlatform());
		if (bVertexAttributeFetch || IsGatherShadedSplatsEnabled(View.GetShaderPlatform()))
		{
			const FRDGBufferDesc GatheredDesc = bVertexAttributeFetch
				? FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), Context.SplatCapacity * VGSSplatPackedRecordUInt32Count)
				: FRDGBufferDesc::CreateStructuredDesc(sizeof(FPackedShadedVGSSplatData), Context.SplatCapacity);
			Buffers.GatheredSplats = GraphBuilder.CreateBuffer(GatheredDesc, TEXT("VGSSplat.GatheredShadedBuffer"));
		}

		if (GetDepthMode(View.GetShaderPlatform()) == EVGSSplatDepthMode::Stochastic)
		{
			const FRDGTextureDesc StochasticDepthDesc = FRDGTextureDesc::Create2D(
				RasterExtent,
				GetStochasticDepthFormat(),
				FClearValueBinding::Black,
				TexCreate_ShaderResource | TexCreate_RenderTargetable);
			Buffers.StochasticDepth = GraphBuilder.CreateTexture(StochasticDepthDesc, TEXT("VGSSplat.StochasticDepth"));
			AddClearRenderTargetPass(GraphBuilder, Buffers.StochasticDepth);
		}
	}

	if (Context.bGPUDriven)
	{
		Buffers.SplatCount = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), 1), TEXT("VGSSplat.SplatCount"));
		Buffers.DrawIndirectArgs = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateIndirectDesc<FRHIDrawIndirectParameters>(1), TEXT("VGSSplat.DrawIndirectArgs"));
	}

	return Buffers;
}

static bool IsSplatVelocityWritten(EVGSSplatDepthMode DepthMode, FRDGTextureRef SceneVelocityTexture)
{
	return IsVelocityEnabled()
		&& DepthMode != EVGSSplatDepthMode::Off
		&& SceneVelocityTexture != nullptr
		&& EnumHasAnyFlags(SceneVelocityTexture->Desc.Flags, TexCreate_RenderTargetable);
}

static void ResolveStochasticDepth(
	FRDGBuilder& GraphBuilder,
	const FSceneView& View,
	FRDGTextureRef StochasticDepthTexture,
	FRDGTextureRef SceneDepthTexture,
	FRDGTextureRef SceneVelocityTexture,
	const FIntRect& ViewRect)
{
	const bool bVelocity = IsSplatVelocityWritten(EVGSSplatDepthMode::Stochastic, SceneVelocityTexture);

	RDG_EVENT_SCOPE(GraphBuilder, "DepthResolve");
	FVGSSplatResolveDepthPS::FParameters* PassParameters = GraphBuilder.AllocParameters<FVGSSplatResolveDepthPS::FParameters>();
	PassParameters->DepthTexture = StochasticDepthTexture;
	if (bVelocity)
	{
		PassParameters->RenderTargets[0] = FRenderTargetBinding(SceneVelocityTexture, ERenderTargetLoadAction::ELoad);
	}
	PassParameters->RenderTargets.DepthStencil = FDepthStencilBinding(SceneDepthTexture, ERenderTargetLoadAction::ELoad, ERenderTargetLoadAction::ENoAction, FExclusiveDepthStencil::DepthWrite_StencilNop);

	FVGSSplatResolveDepthPS::FPermutationDomain PermutationVector;
	PermutationVector.Set<FVGSSplatResolveDepthPS::FWriteVelocity>(bVelocity);
	TShaderMapRef<FVGSSplatResolveDepthPS> PixelShader(GetGlobalShaderMap(View.GetShaderPlatform()), PermutationVector);
	FRHIBlendState* BlendState = nullptr;
	FRHIRasterizerState* RasterizerState = nullptr;
	FPixelShaderUtils::AddFullscreenPass(
		GraphBuilder,
		GetGlobalShaderMap(View.GetShaderPlatform()),
		RDG_EVENT_NAME("VGSSplat.ResolveDepth"),
		PixelShader,
		PassParameters,
		ViewRect,
		BlendState,
		RasterizerState,
		TStaticDepthStencilState<true, CF_GreaterEqual>::GetRHI());
}

void RasterizeHardware(
	FRDGBuilder& GraphBuilder,
	const FSceneView& View,
	TUniformBufferRef<FViewUniformShaderParameters> ViewUniformBuffer,
	int32 DownsampleFactor,
	FRDGTextureRef SceneDepthTexture,
	FRDGTextureRef SceneVelocityTexture,
	const VGSSplat::FRenderContext& Context,
	const VGSSplat::FRenderBuffers& RenderBuffers,
	const FScreenPassRenderTarget& Output,
	VGSSplat::FRenderStats& RenderStats,
	const VGSSplat::FStatsSubmission& StatsSubmission,
	ERenderTargetLoadAction ColorLoadAction = ERenderTargetLoadAction::ELoad,
	// VGS CHANGE: for a lit proxy, its normals by shaded slot; the depth moments come back in
	// OutDepthMoments for VGSSplatGBuffer.usf instead of being resolved into scene depth.
	FRDGBufferRef ShadedNormalBuffer = nullptr,
	FRDGBufferRef ShadedMotionBuffer = nullptr,
	FRDGTextureRef* OutDepthMoments = nullptr,
	FRDGTextureRef* OutNormalZ = nullptr // VGS CHANGE: and the normals' z, blended alike
)
{
	const uint32 NumSplats = Context.SplatCapacity;
	FRDGBufferRef ShadedVGSSplatBuffer = RenderBuffers.ShadedSplats;
	FRDGBufferRef SplatCountBuffer = RenderBuffers.SplatCount;
	const bool bGpuDrivenPipeline = Context.bGPUDriven;
	const bool bLit = ShadedNormalBuffer != nullptr; // VGS CHANGE

	const EVGSSplatDepthMode DepthMode = GetDepthMode(View.GetShaderPlatform());
	const uint32 SortElementCount = NumSplats;
	FRDGBufferRef DrawIndirectArgs = RenderBuffers.DrawIndirectArgs;

	if (bGpuDrivenPipeline)
	{
		FGlobalShaderMap* ShaderMap = GetGlobalShaderMap(View.GetShaderPlatform());

		FVGSSplatDrawIndirectArgsCS::FParameters* Parameters = GraphBuilder.AllocParameters<FVGSSplatDrawIndirectArgsCS::FParameters>();
		Parameters->SplatCountBuffer = GraphBuilder.CreateSRV(SplatCountBuffer, PF_R32_UINT);
		Parameters->RenderOverflow = GraphBuilder.CreateSRV(RenderBuffers.Overflow, PF_R32_UINT);
		Parameters->RWDrawIndirectArgs = GraphBuilder.CreateUAV(DrawIndirectArgs, PF_R32_UINT);
		RenderStats.SetShaderParameters(GraphBuilder, StatsSubmission.NumProxies, StatsSubmission.NumClusters, StatsSubmission.NumSplats, Parameters->Stats);

		TShaderMapRef<FVGSSplatDrawIndirectArgsCS> SetupCS(ShaderMap);
		FComputeShaderUtils::AddPass(
			GraphBuilder,
			RDG_EVENT_NAME("VGSSplat.DrawIndirectArgs"),
			SetupCS,
			Parameters,
			FIntVector(1, 1, 1));
	}

	// Back-to-front sort
	const bool bExternalScratch = bGpuDrivenPipeline;
	FRDGBufferRef const* GPUSortKeysBuffer = RenderBuffers.SortKeys;
	FRDGBufferRef const* GPUSortValuesBuffer = RenderBuffers.SortValues;

	if (!bExternalScratch)
	{
		AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(GPUSortKeysBuffer[1], PF_R32_UINT), 0);
		AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(GPUSortValuesBuffer[1], PF_R32_UINT), 0);
	}

	const uint32 KeyMask = GetSortKeyMask(View.GetShaderPlatform());
	const int32 SortedBufferIndex = GetGPUSortPassCount(KeyMask) % 2;

	{
		RDG_EVENT_SCOPE(GraphBuilder, "Sort");
		FGPUSortPassParameters* PassParameters = GraphBuilder.AllocParameters<FGPUSortPassParameters>();
		PassParameters->RemoteKeySRVs0 = GraphBuilder.CreateSRV(GPUSortKeysBuffer[0], PF_R32_UINT);
		PassParameters->RemoteKeySRVs1 = GraphBuilder.CreateSRV(GPUSortKeysBuffer[1], PF_R32_UINT);
		PassParameters->RemoteKeyUAVs0 = GraphBuilder.CreateUAV(GPUSortKeysBuffer[0], PF_R32_UINT);
		PassParameters->RemoteKeyUAVs1 = GraphBuilder.CreateUAV(GPUSortKeysBuffer[1], PF_R32_UINT);
		PassParameters->RemoteValueSRVs0 = GraphBuilder.CreateSRV(GPUSortValuesBuffer[0], PF_R32_UINT);
		PassParameters->RemoteValueSRVs1 = GraphBuilder.CreateSRV(GPUSortValuesBuffer[1], PF_R32_UINT);
		PassParameters->RemoteValueUAVs0 = GraphBuilder.CreateUAV(GPUSortValuesBuffer[0], PF_R32_UINT);
		PassParameters->RemoteValueUAVs1 = GraphBuilder.CreateUAV(GPUSortValuesBuffer[1], PF_R32_UINT);
		PassParameters->SplatCountSRV = SplatCountBuffer ? GraphBuilder.CreateSRV(SplatCountBuffer, PF_R32_UINT) : nullptr;

		GraphBuilder.AddPass(
			RDG_EVENT_NAME("VGSSplat.SortGPU%s", SplatCountBuffer ? TEXT(".Indirect") : TEXT("")),
			PassParameters,
			ERDGPassFlags::Compute,
			[PassParameters, bGpuDrivenPipeline, SortElementCount, KeyMask, SortedBufferIndex, FeatureLevel = View.GetFeatureLevel()]
			(FRDGAsyncTask, FRHICommandList& RHICmdList)
			{
				FGPUSortBuffers SortBuffers;
				SortBuffers.RemoteKeySRVs[0] = PassParameters->RemoteKeySRVs0->GetRHI();
				SortBuffers.RemoteKeySRVs[1] = PassParameters->RemoteKeySRVs1->GetRHI();
				SortBuffers.RemoteKeyUAVs[0] = PassParameters->RemoteKeyUAVs0->GetRHI();
				SortBuffers.RemoteKeyUAVs[1] = PassParameters->RemoteKeyUAVs1->GetRHI();
				SortBuffers.RemoteValueSRVs[0] = PassParameters->RemoteValueSRVs0->GetRHI();
				SortBuffers.RemoteValueSRVs[1] = PassParameters->RemoteValueSRVs1->GetRHI();
				SortBuffers.RemoteValueUAVs[0] = PassParameters->RemoteValueUAVs0->GetRHI();
				SortBuffers.RemoteValueUAVs[1] = PassParameters->RemoteValueUAVs1->GetRHI();

				const FRHITransitionInfo SortBufferToUAV[] = {
					FRHITransitionInfo(SortBuffers.RemoteKeyUAVs[0],   ERHIAccess::Unknown, ERHIAccess::UAVCompute),
					FRHITransitionInfo(SortBuffers.RemoteKeyUAVs[1],   ERHIAccess::Unknown, ERHIAccess::UAVCompute),
					FRHITransitionInfo(SortBuffers.RemoteValueUAVs[0], ERHIAccess::Unknown, ERHIAccess::UAVCompute),
					FRHITransitionInfo(SortBuffers.RemoteValueUAVs[1], ERHIAccess::Unknown, ERHIAccess::UAVCompute),
				};
				RHICmdList.Transition(MakeArrayView(SortBufferToUAV));

#if VGSSPLAT_ENGINE_5_9 // VGS CHANGE
				const int32 ResultIndex = bGpuDrivenPipeline
					? SortGPUBuffersIndirect(RHICmdList, SortBuffers, 0, KeyMask, PassParameters->SplatCountSRV->GetRHI(), FeatureLevel)
					: SortGPUBuffers(RHICmdList, SortBuffers, 0, KeyMask, SortElementCount, FeatureLevel);
#else
				const int32 ResultIndex = SortGPUBuffers(RHICmdList, SortBuffers, 0, KeyMask, SortElementCount, FeatureLevel);
#endif
				check(ResultIndex == SortedBufferIndex);
				RHICmdList.Transition(MakeArrayView(SortBufferToUAV));
			});
	}

	const bool bVertexAttributeFetch = IsVertexAttributeFetchEnabled(View.GetShaderPlatform());
	// VGS CHANGE: a lit proxy's records stay in place, for its normals (VGSSplat::SupportsLit
	// keeps it off platforms that need vertex attribute fetch).
	const bool bGatherShadedSplats = !bLit && (bVertexAttributeFetch || IsGatherShadedSplatsEnabled(View.GetShaderPlatform()));
	if (bGatherShadedSplats)
	{
		RDG_EVENT_SCOPE(GraphBuilder, "Gather");
		FRDGBufferRef GatheredShadedVGSSplatBuffer = RenderBuffers.GatheredSplats;

		FGatherShadedVGSSplatCS::FPermutationDomain PermutationVector;
		PermutationVector.Set<FGatherShadedVGSSplatCS::FGpuDrivenPipeline>(bGpuDrivenPipeline);
		PermutationVector.Set<FGatherShadedVGSSplatCS::FVertexAttributeFetch>(bVertexAttributeFetch);
		TShaderMapRef<FGatherShadedVGSSplatCS> ComputeShader(GetGlobalShaderMap(View.GetShaderPlatform()), PermutationVector);

		FGatherShadedVGSSplatCS::FParameters* PassParameters =
			GraphBuilder.AllocParameters<FGatherShadedVGSSplatCS::FParameters>();
		PassParameters->View = ViewUniformBuffer;
		PassParameters->NumSplats = NumSplats;
		PassParameters->ShadedVGSSplatBuffer = GraphBuilder.CreateSRV(ShadedVGSSplatBuffer);
		PassParameters->SortedIndexBuffer = GraphBuilder.CreateSRV(GPUSortValuesBuffer[SortedBufferIndex], PF_R32_UINT);
		PassParameters->SplatCountBuffer = bGpuDrivenPipeline ? GraphBuilder.CreateSRV(SplatCountBuffer, PF_R32_UINT) : nullptr;
		if (bVertexAttributeFetch)
		{
			PassParameters->RWGatheredShadedVGSSplatVertexBuffer = GraphBuilder.CreateUAV(GatheredShadedVGSSplatBuffer, PF_R32_UINT);
		}
		else
		{
			PassParameters->RWGatheredShadedVGSSplatBuffer = GraphBuilder.CreateUAV(GatheredShadedVGSSplatBuffer);
		}

		const FIntVector GroupCount = FComputeShaderUtils::GetGroupCountWrapped(NumSplats, FGatherShadedVGSSplatCS::GetThreadGroupSize1D());
		FComputeShaderUtils::AddPass(
			GraphBuilder,
			RDG_EVENT_NAME("VGSSplat.GatherShadedSplats"),
			ERDGPassFlags::Compute,
			ComputeShader,
			PassParameters,
			GroupCount);
		ShadedVGSSplatBuffer = GatheredShadedVGSSplatBuffer;
	}

	const bool bVelocity = !bLit && IsSplatVelocityWritten(DepthMode, SceneVelocityTexture); // VGS CHANGE: not lit

	// VGS CHANGE: a lit proxy is drawn as expected depth is, whatever r.VGSSplat.Depth says.
	const bool bHardwareDepth = !bLit && (DepthMode == EVGSSplatDepthMode::Hardware);
	const bool bStochasticDepth = !bLit && RenderBuffers.StochasticDepth != nullptr;
	const bool bExpectedDepth = bLit || (DepthMode == EVGSSplatDepthMode::Expected);

	FRDGTextureRef DepthTexture = bStochasticDepth ? RenderBuffers.StochasticDepth : nullptr;

	FRDGTextureRef DepthMomentsTexture = nullptr;
	if (bExpectedDepth)
	{
		const FRDGTextureDesc MomentsDesc = FRDGTextureDesc::Create2D(
			Output.Texture->Desc.Extent,
			PF_FloatRGBA,
			FClearValueBinding::Black,
			TexCreate_ShaderResource | TexCreate_RenderTargetable);
		DepthMomentsTexture = GraphBuilder.CreateTexture(MomentsDesc, TEXT("VGSSplat.DepthMoments"));
	}
	FRDGTextureRef NormalZTexture = nullptr; // VGS CHANGE
	if (bLit)
	{
		const FRDGTextureDesc NormalZDesc = FRDGTextureDesc::Create2D(
			Output.Texture->Desc.Extent,
			PF_FloatRGBA,
			FClearValueBinding::Black,
			TexCreate_ShaderResource | TexCreate_RenderTargetable);
		NormalZTexture = GraphBuilder.CreateTexture(NormalZDesc, TEXT("VGSSplat.NormalZ"));
	}

	// Rasterization
	{
		RDG_EVENT_SCOPE(GraphBuilder, "Raster");
		FHardwareRasterizeVGSSplatVS::FPermutationDomain VSPermutationVector;
		VSPermutationVector.Set<FHardwareRasterizeVGSSplatVS::FGatherShadedSplats>(bGatherShadedSplats);
		VSPermutationVector.Set<FHardwareRasterizeVGSSplatVS::FVertexAttributeFetch>(bVertexAttributeFetch && !bLit);
		VSPermutationVector.Set<FHardwareRasterizeVGSSplatVS::FLit>(bLit); // VGS CHANGE
		TShaderMapRef<FHardwareRasterizeVGSSplatVS> VertexShader(GetGlobalShaderMap(View.GetShaderPlatform()), VSPermutationVector);

		FHardwareRasterizeVGSSplatPS::FPermutationDomain PermutationVector;
		PermutationVector.Set<FHardwareRasterizeVGSSplatPS::FWriteStochasticDepth>(bStochasticDepth);
		PermutationVector.Set<FHardwareRasterizeVGSSplatPS::FWriteVelocity>(bVelocity && bHardwareDepth);
		PermutationVector.Set<FHardwareRasterizeVGSSplatPS::FUseBlueNoise>(bStochasticDepth && IsBlueNoiseEnabled());
		PermutationVector.Set<FHardwareRasterizeVGSSplatPS::FWriteExpectedDepth>(bExpectedDepth);
		PermutationVector.Set<FHardwareRasterizeVGSSplatPS::FSuperSample>(DownsampleFactor > 1);
		PermutationVector.Set<FHardwareRasterizeVGSSplatPS::FLit>(bLit); // VGS CHANGE
		TShaderMapRef<FHardwareRasterizeVGSSplatPS> PixelShader(GetGlobalShaderMap(View.GetShaderPlatform()), PermutationVector);

		FHardwareRasterizeVGSSplatPassParameters* PassParameters = GraphBuilder.AllocParameters<FHardwareRasterizeVGSSplatPassParameters>();
		{
			PassParameters->VS.View = ViewUniformBuffer;
			PassParameters->VS.ShadedVGSSplatBuffer = bVertexAttributeFetch
				? nullptr
				: GraphBuilder.CreateSRV(ShadedVGSSplatBuffer);
			PassParameters->VS.SortedIndexBuffer = bGatherShadedSplats
				? nullptr
				: GraphBuilder.CreateSRV(GPUSortValuesBuffer[SortedBufferIndex], PF_R32_UINT);
			PassParameters->GatheredSplatVertexBuffer = bVertexAttributeFetch ? ShadedVGSSplatBuffer : nullptr;
			PassParameters->VS.ShadedNormalBuffer = bLit ? GraphBuilder.CreateSRV(ShadedNormalBuffer) : nullptr; // VGS CHANGE
			PassParameters->VS.ShadedMotionBuffer = bLit ? GraphBuilder.CreateSRV(ShadedMotionBuffer) : nullptr;
			PassParameters->PS.View = ViewUniformBuffer;
			PassParameters->PS.BlueNoise = CreateUniformBufferImmediate(GetBlueNoiseGlobalParameters(), EUniformBufferUsage::UniformBuffer_SingleDraw);
			PassParameters->PS.OpacityThreshold = GetHardwareRasterizationOpacityThreshold();
			PassParameters->PS.ExpectedDepthScale = GetExpectedDepthScale();
			PassParameters->PS.FalloffParameters = GetFalloffParameters();
			PassParameters->PS.SuperSampleGrid = DownsampleFactor;
			PassParameters->PS.StochasticSeedOffset = Context.Tile.DepthSlice * Context.SplatCapacity;
			PassParameters->RenderTargets[0] = FRenderTargetBinding(Output.Texture, ColorLoadAction);
			if (bStochasticDepth)
			{
				PassParameters->RenderTargets[1] = FRenderTargetBinding(DepthTexture, ERenderTargetLoadAction::ELoad);
			}
			if (bVelocity && bHardwareDepth)
			{
				PassParameters->RenderTargets[1] = FRenderTargetBinding(SceneVelocityTexture, ERenderTargetLoadAction::ELoad);
			}
			if (bExpectedDepth)
			{
				PassParameters->RenderTargets[1] = FRenderTargetBinding(DepthMomentsTexture, ERenderTargetLoadAction::EClear);
			}
			if (NormalZTexture)
			{
				PassParameters->RenderTargets[2] = FRenderTargetBinding(NormalZTexture, ERenderTargetLoadAction::EClear); // VGS CHANGE
			}
			const FExclusiveDepthStencil::Type DepthStencilAccess = bHardwareDepth
				? FExclusiveDepthStencil::DepthWrite_StencilNop
				: FExclusiveDepthStencil::DepthRead_StencilNop;
			PassParameters->RenderTargets.DepthStencil = FDepthStencilBinding(SceneDepthTexture, ERenderTargetLoadAction::ELoad, ERenderTargetLoadAction::ENoAction, DepthStencilAccess);

			// Optional GPU-Driven Pipeline binding
			PassParameters->DrawIndirectArgs = DrawIndirectArgs;
		}

		GraphBuilder.AddPass(
			RDG_EVENT_NAME("VGSSplat.HardwareRasterize"),
			PassParameters,
			ERDGPassFlags::Raster,
			[PassParameters, bGpuDrivenPipeline, bStochasticDepth, bHardwareDepth, bExpectedDepth, bLit, bVertexAttributeFetch, NumSplats, VertexShader, PixelShader, ViewRect = Output.ViewRect, TileRect = Context.Tile.Rect](FRDGAsyncTask, FRHICommandList& RHICmdList) // VGS CHANGE: bLit
			{
				FGraphicsPipelineStateInitializer GraphicsPSOInit;
				RHICmdList.ApplyCachedRenderTargets(GraphicsPSOInit);

				// RT0: premultiplied alpha OVER
				// RT1: stochastic depth
				if (bStochasticDepth)
				{
					GraphicsPSOInit.BlendState = TStaticBlendState<
						CW_RGBA, BO_Add, BF_One, BF_InverseSourceAlpha, BO_Add, BF_Zero, BF_InverseSourceAlpha,
						CW_RED,  BO_Max, BF_One, BF_One, BO_Max, BF_One, BF_One
					>::GetRHI();
				}
				else if (bLit)
				{
					// VGS CHANGE: the UNDER operator below on three targets, the normals' z in the third.
					GraphicsPSOInit.BlendState = TStaticBlendState<
						CW_RGBA, BO_Add, BF_DestAlpha, BF_One, BO_Add, BF_Zero, BF_InverseSourceAlpha,
						CW_RGBA, BO_Add, BF_DestAlpha, BF_One, BO_Add, BF_Zero, BF_InverseSourceAlpha,
						CW_RGBA, BO_Add, BF_DestAlpha, BF_One, BO_Add, BF_Zero, BF_InverseSourceAlpha
					>::GetRHI();
				}
				else if (bExpectedDepth)
				{
					// UNDER operator:
					// rgb += src * DestAlpha
					// a = (1 - srcAlpha) * DestAlpha
					GraphicsPSOInit.BlendState = TStaticBlendState<
						CW_RGBA, BO_Add, BF_DestAlpha, BF_One, BO_Add, BF_Zero, BF_InverseSourceAlpha,
						CW_RGBA, BO_Add, BF_DestAlpha, BF_One, BO_Add, BF_Zero, BF_InverseSourceAlpha
					>::GetRHI();
				}
				else
				{
					GraphicsPSOInit.BlendState = TStaticBlendState<
						CW_RGBA, BO_Add, BF_One, BF_InverseSourceAlpha, BO_Add, BF_Zero, BF_InverseSourceAlpha
					>::GetRHI();
				}
				GraphicsPSOInit.RasterizerState = TStaticRasterizerState<FM_Solid, CM_None>::GetRHI();
				GraphicsPSOInit.DepthStencilState = bHardwareDepth
					? TStaticDepthStencilState<true, CF_GreaterEqual>::GetRHI()
					: TStaticDepthStencilState<false, CF_GreaterEqual>::GetRHI();
				GraphicsPSOInit.BoundShaderState.VertexDeclarationRHI = bVertexAttributeFetch
					? GVGSSplatInstanceVertexDeclaration.VertexDeclarationRHI
					: GEmptyVertexDeclaration.VertexDeclarationRHI;
				GraphicsPSOInit.BoundShaderState.VertexShaderRHI = VertexShader.GetVertexShader();
				GraphicsPSOInit.BoundShaderState.PixelShaderRHI = PixelShader.GetPixelShader();
				GraphicsPSOInit.PrimitiveType = PT_TriangleStrip;
				SetGraphicsPipelineState(RHICmdList, GraphicsPSOInit, 0);

				RHICmdList.SetViewport(ViewRect.Min.X, ViewRect.Min.Y, 0.0f, ViewRect.Max.X, ViewRect.Max.Y, 1.0f);
				RHICmdList.SetScissorRect(true, TileRect.Min.X, TileRect.Min.Y, TileRect.Max.X, TileRect.Max.Y);

				SetShaderParameters(RHICmdList, VertexShader, VertexShader.GetVertexShader(), PassParameters->VS);
				SetShaderParameters(RHICmdList, PixelShader, PixelShader.GetPixelShader(), PassParameters->PS);

				if (bVertexAttributeFetch)
				{
					PassParameters->GatheredSplatVertexBuffer->MarkResourceAsUsed();
					RHICmdList.SetStreamSource(0, PassParameters->GatheredSplatVertexBuffer->GetRHI(), 0);
				}

				if (PassParameters->DrawIndirectArgs != nullptr)
				{
					PassParameters->DrawIndirectArgs->MarkResourceAsUsed();
					RHICmdList.DrawPrimitiveIndirect(PassParameters->DrawIndirectArgs->GetIndirectRHICallBuffer(), 0);
				}
				else
				{
					// 2 triangles (triangle strip, 4 vertices) per splat instance
					RHICmdList.DrawPrimitive(0, 2, NumSplats);
				}

				RHICmdList.SetScissorRect(false, 0, 0, 0, 0);
			}
		);
	}

	if (bLit)
	{
		// VGS CHANGE: resolved by VGSSplatGBuffer.usf, which writes scene depth itself.
		check(OutDepthMoments != nullptr && OutNormalZ != nullptr);
		*OutDepthMoments = DepthMomentsTexture;
		*OutNormalZ = NormalZTexture;
	}
	else if (bExpectedDepth)
	{
		RDG_EVENT_SCOPE(GraphBuilder, "DepthResolve");
		FVGSSplatExpectedDepthPS::FParameters* PassParameters = GraphBuilder.AllocParameters<FVGSSplatExpectedDepthPS::FParameters>();
		PassParameters->View = ViewUniformBuffer;
		PassParameters->DepthMomentsTexture = DepthMomentsTexture;
		PassParameters->ExpectedDepthScale = GetExpectedDepthScale();
		PassParameters->RenderTargets.DepthStencil = FDepthStencilBinding(SceneDepthTexture, ERenderTargetLoadAction::ELoad, ERenderTargetLoadAction::ENoAction, FExclusiveDepthStencil::DepthWrite_StencilNop);

		TShaderMapRef<FVGSSplatExpectedDepthPS> PixelShader(GetGlobalShaderMap(View.GetShaderPlatform()));
		FPixelShaderUtils::AddFullscreenPass(
			GraphBuilder,
			GetGlobalShaderMap(View.GetShaderPlatform()),
			RDG_EVENT_NAME("VGSSplat.ExpectedDepth"),
			PixelShader,
			PassParameters,
			Output.ViewRect,
			nullptr,
			nullptr,
			TStaticDepthStencilState<true, CF_GreaterEqual>::GetRHI());

		if (bVelocity)
		{
			FVGSSplatResolveVelocityPS::FParameters* VelocityParams = GraphBuilder.AllocParameters<FVGSSplatResolveVelocityPS::FParameters>();
			VelocityParams->View = ViewUniformBuffer;
			VelocityParams->BlueNoise = CreateUniformBufferImmediate(GetBlueNoiseGlobalParameters(), EUniformBufferUsage::UniformBuffer_SingleDraw);
			VelocityParams->DepthMomentsTexture = DepthMomentsTexture;
			VelocityParams->RenderTargets[0] = FRenderTargetBinding(SceneVelocityTexture, ERenderTargetLoadAction::ELoad);

			FVGSSplatResolveVelocityPS::FPermutationDomain VelocityPermutationVector;
			VelocityPermutationVector.Set<FVGSSplatResolveVelocityPS::FUseBlueNoise>(IsBlueNoiseEnabled());
			TShaderMapRef<FVGSSplatResolveVelocityPS> VelocityShader(GetGlobalShaderMap(View.GetShaderPlatform()), VelocityPermutationVector);
			FPixelShaderUtils::AddFullscreenPass(
				GraphBuilder,
				GetGlobalShaderMap(View.GetShaderPlatform()),
				RDG_EVENT_NAME("VGSSplat.ResolveVelocity"),
				VelocityShader,
				VelocityParams,
				Output.ViewRect);
		}
	}
#if 0
	// TODO: Consider re-enabling two-pass approach for animated splats
	if VelocityMode == 2
	{
		TShaderMapRef<FHardwareRasterizeVGSSplatVS> VertexShader(GetGlobalShaderMap(View.GetShaderPlatform()));

		FVGSSplatHardwareRasterizeStochasticDepthPS::FPermutationDomain PermutationVector;
		PermutationVector.Set<FVGSSplatHardwareRasterizeStochasticDepthPS::FUseBlueNoise>(IsBlueNoiseEnabled());
		PermutationVector.Set<FVGSSplatHardwareRasterizeStochasticDepthPS::FWriteVelocity>(bVelocity);
		TShaderMapRef<FVGSSplatHardwareRasterizeStochasticDepthPS> PixelShader(GetGlobalShaderMap(View.GetShaderPlatform()), PermutationVector);

		FHardwareRasterizeStochasticDepthPassParameters* PassParameters = GraphBuilder.AllocParameters<FHardwareRasterizeStochasticDepthPassParameters>();
		{
			PassParameters->VS.View = ViewUniformBuffer;
			PassParameters->VS.ShadedVGSSplatBuffer = GraphBuilder.CreateSRV(ShadedVGSSplatBuffer);
			PassParameters->VS.SortedIndexBuffer = GraphBuilder.CreateSRV(GPUSortValuesBuffer[SortedBufferIndex], PF_R32_UINT);
			PassParameters->PS.View = ViewUniformBuffer;
			PassParameters->PS.BlueNoise = CreateUniformBufferImmediate(GetBlueNoiseGlobalParameters(), EUniformBufferUsage::UniformBuffer_SingleDraw);
			PassParameters->PS.FalloffParameters = GetFalloffParameters();
			if (bVelocity)
			{
				PassParameters->RenderTargets[0] = FRenderTargetBinding(SceneVelocityTexture, ERenderTargetLoadAction::ELoad);
			}
			PassParameters->RenderTargets.DepthStencil = FDepthStencilBinding(SceneDepthTexture, ERenderTargetLoadAction::ELoad, ERenderTargetLoadAction::ENoAction, FExclusiveDepthStencil::DepthWrite_StencilNop);
			PassParameters->DrawIndirectArgs = DrawIndirectArgs;
		}

		GraphBuilder.AddPass(
			RDG_EVENT_NAME("VGSSplat.StochasticDepth"),
			PassParameters,
			ERDGPassFlags::Raster,
			[PassParameters, NumSplats, VertexShader, PixelShader, ViewRect = Output.ViewRect](FRDGAsyncTask, FRHICommandList& RHICmdList)
			{
				FGraphicsPipelineStateInitializer GraphicsPSOInit;
				RHICmdList.ApplyCachedRenderTargets(GraphicsPSOInit);

				GraphicsPSOInit.BlendState = TStaticBlendState<>::GetRHI();
				GraphicsPSOInit.RasterizerState = TStaticRasterizerState<FM_Solid, CM_None>::GetRHI();
				GraphicsPSOInit.DepthStencilState = TStaticDepthStencilState<true, CF_GreaterEqual>::GetRHI();
				GraphicsPSOInit.BoundShaderState.VertexDeclarationRHI = GEmptyVertexDeclaration.VertexDeclarationRHI;
				GraphicsPSOInit.BoundShaderState.VertexShaderRHI = VertexShader.GetVertexShader();
				GraphicsPSOInit.BoundShaderState.PixelShaderRHI = PixelShader.GetPixelShader();
				GraphicsPSOInit.PrimitiveType = PT_TriangleStrip;
				SetGraphicsPipelineState(RHICmdList, GraphicsPSOInit, 0);

				RHICmdList.SetViewport(ViewRect.Min.X, ViewRect.Min.Y, 0.0f, ViewRect.Max.X, ViewRect.Max.Y, 1.0f);

				SetShaderParameters(RHICmdList, VertexShader, VertexShader.GetVertexShader(), PassParameters->VS);
				SetShaderParameters(RHICmdList, PixelShader, PixelShader.GetPixelShader(), PassParameters->PS);

				if (PassParameters->DrawIndirectArgs != nullptr)
				{
					PassParameters->DrawIndirectArgs->MarkResourceAsUsed();
					RHICmdList.DrawPrimitiveIndirect(PassParameters->DrawIndirectArgs->GetIndirectRHICallBuffer(), 0);
				}
				else
				{
					RHICmdList.DrawPrimitive(0, 2, NumSplats);
				}
			}
		);
	}
#endif
}

void RasterizeTiledCompute(
	FRDGBuilder& GraphBuilder,
	const FSceneView& View,
	TUniformBufferRef<FViewUniformShaderParameters> ViewUniformBuffer,
	uint32 NumSplats,
	FRDGBufferRef ShadedVGSSplatBuffer,
	const FScreenPassRenderTarget& Output
)
{
	FIntPoint TileDimension = CalcTileDimension(Output.ViewRect);
	uint32 NumTiles = TileDimension.X * TileDimension.Y;

	FRDGBufferRef TileCountBuffer = GraphBuilder.CreateBuffer(
		FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), NumTiles),
		TEXT("VGSSplat.TileCount")
	);
	AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(TileCountBuffer, PF_R32_UINT), 0);

	FRDGBufferRef MinDepthPerTileBuffer = GraphBuilder.CreateBuffer(
		FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), NumTiles),
		TEXT("VGSSplat.MinDepthPerTile")
	);
	const uint32 asuint_FLOAT_MAX = 0x7F7FFFFF;
	AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(MinDepthPerTileBuffer, PF_R32_UINT), asuint_FLOAT_MAX);

	FRDGBufferRef MaxDepthPerTileBuffer = GraphBuilder.CreateBuffer(
		FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), NumTiles),
		TEXT("VGSSplat.MaxDepthPerTile")
	);
	AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(MaxDepthPerTileBuffer, PF_R32_UINT), 0);

	FRDGBufferRef TileDebugBuffer = GraphBuilder.CreateBuffer(
		FRDGBufferDesc::CreateStructuredDesc(sizeof(FShadedVGSSplatData), NumSplats),
		TEXT("VGSSplat.TileDebugBuffer")
	);

	{
		RDG_EVENT_SCOPE(GraphBuilder, "TileBinning");
		FTileCountVGSSplatCS::FPermutationDomain PermutationVector;
		PermutationVector.Set<FTileCountVGSSplatCS::FShaderDebug>(IsDebug());
		TShaderMapRef<FTileCountVGSSplatCS> ComputeShader(GetGlobalShaderMap(View.GetShaderPlatform()), PermutationVector);

		FTileCountVGSSplatCS::FParameters* PassParameters = GraphBuilder.AllocParameters<FTileCountVGSSplatCS::FParameters>();
		{
			PassParameters->View = ViewUniformBuffer;
			PassParameters->NumSplats = NumSplats;
			PassParameters->ShadedVGSSplatBuffer = GraphBuilder.CreateSRV(ShadedVGSSplatBuffer);
			PassParameters->TileSize = GetTileSize();
			PassParameters->TileDimension = TileDimension;
			PassParameters->RWTileCountBuffer = GraphBuilder.CreateUAV(TileCountBuffer, PF_R32_UINT);
			PassParameters->RWMinDepthPerTileBuffer = GraphBuilder.CreateUAV(MinDepthPerTileBuffer, PF_R32_UINT);
			PassParameters->RWMaxDepthPerTileBuffer = GraphBuilder.CreateUAV(MaxDepthPerTileBuffer, PF_R32_UINT);
			PassParameters->RWTileDebugBuffer = GraphBuilder.CreateUAV(TileDebugBuffer);
		}

		FIntVector GroupCount = FComputeShaderUtils::GetGroupCountWrapped(PassParameters->NumSplats, FTileCountVGSSplatCS::GetThreadGroupSize1D());
		FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("VGSSplat.TileCount"), ERDGPassFlags::Compute, ComputeShader, PassParameters, GroupCount);
	}

	// Prefix sum
	FRDGBufferRef SplatOffsetPerTileBuffer = GraphBuilder.CreateBuffer(
		FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), NumTiles),
		TEXT("VGSSplat.SplatOffsetPerTileBuffer")
	);

	{
		RDG_EVENT_SCOPE(GraphBuilder, "TileBinning");
		TShaderMapRef<FPrefixSumVGSSplatCS> ComputeShader(GetGlobalShaderMap(View.GetShaderPlatform()));
		FPrefixSumVGSSplatCS::FParameters* PassParameters = GraphBuilder.AllocParameters<FPrefixSumVGSSplatCS::FParameters>();
		{
			PassParameters->NumItems = NumTiles;
			PassParameters->ItemBuffer = GraphBuilder.CreateSRV(TileCountBuffer, PF_R32_UINT);
			PassParameters->RWPrefixSumBuffer = GraphBuilder.CreateUAV(SplatOffsetPerTileBuffer, PF_R32_UINT);
		}

		FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("VGSSplat.PrefixSum"), ERDGPassFlags::Compute, ComputeShader, PassParameters, FIntVector(1, 1, 1));
	}

	// Allocate and fill sort buffers
	int32 MaxSplatOverlap = GetMaxSplatOverlap();
	FRDGBufferRef SortKeyBuffer = GraphBuilder.CreateBuffer(
		FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), NumSplats * MaxSplatOverlap),
		TEXT("VGSSplat.SortKeyBuffer")
	);
	FRDGBufferRef SplatIndexBuffer = GraphBuilder.CreateBuffer(
		FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), NumSplats * MaxSplatOverlap),
		TEXT("VGSSplat.SplatIndexBuffer")
	);
	FRDGBufferRef NumSplatsPerTileBuffer = GraphBuilder.CreateBuffer(
		FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), NumTiles),
		TEXT("VGSSplat.SplatIndexAllocBuffer")
	);
	const uint32 SortElementCount = NumSplats * MaxSplatOverlap;

	{
		RDG_EVENT_SCOPE(GraphBuilder, "TileBinning");
		AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(SortKeyBuffer, PF_R32_UINT), 0xffffffff);
		AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(NumSplatsPerTileBuffer, PF_R32_UINT), 0);
		AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(SplatIndexBuffer, PF_R32_UINT), 0xffffffff);

		TShaderMapRef<FFillSplatIndexListVGSSplatCS> ComputeShader(GetGlobalShaderMap(View.GetShaderPlatform()));
		FFillSplatIndexListVGSSplatCS::FParameters* PassParameters = GraphBuilder.AllocParameters<FFillSplatIndexListVGSSplatCS::FParameters>();
		{
			PassParameters->View = ViewUniformBuffer;
			PassParameters->NumSplats = NumSplats;
			PassParameters->ShadedVGSSplatBuffer = GraphBuilder.CreateSRV(ShadedVGSSplatBuffer);
			PassParameters->TileSize = GetTileSize();
			PassParameters->TileDimension = TileDimension;
			PassParameters->SplatOffsetPerTileBuffer = GraphBuilder.CreateSRV(SplatOffsetPerTileBuffer, PF_R32_UINT);
			PassParameters->MinDepthPerTileBuffer = GraphBuilder.CreateSRV(MinDepthPerTileBuffer, PF_R32_UINT);
			PassParameters->MaxDepthPerTileBuffer = GraphBuilder.CreateSRV(MaxDepthPerTileBuffer, PF_R32_UINT);
			PassParameters->RWNumSplatsPerTileBuffer = GraphBuilder.CreateUAV(NumSplatsPerTileBuffer, PF_R32_UINT);
			PassParameters->RWSortKeyBuffer = GraphBuilder.CreateUAV(SortKeyBuffer, PF_R32_UINT);
			PassParameters->RWSplatIndexBuffer = GraphBuilder.CreateUAV(SplatIndexBuffer, PF_R32_UINT);
		}

		FIntVector GroupCount = FComputeShaderUtils::GetGroupCountWrapped(NumSplats, FFillSplatIndexListVGSSplatCS::GetThreadGroupSize1D());
		FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("VGSSplat.FillSplatIndexList"), ERDGPassFlags::Compute, ComputeShader, PassParameters, GroupCount);
	}

	// GPU Radix sort
	FRDGBufferRef GPUSortKeysBuffer[] = {
		SortKeyBuffer,
		GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), SortElementCount), TEXT("VGSSplat.SortKeys1")),
	};
	FRDGBufferRef GPUSortValuesBuffer[] = {
		SplatIndexBuffer,
		GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), SortElementCount), TEXT("VGSSplat.SortValues1")),
	};
	AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(GPUSortKeysBuffer[1], PF_R32_UINT), 0);
	AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(GPUSortValuesBuffer[1], PF_R32_UINT), 0);

	const uint32 KeyMask = 0xFFFFFFFF;
	const int32 SortedBufferIndex = GetGPUSortPassCount(KeyMask) % 2;
	{
		RDG_EVENT_SCOPE(GraphBuilder, "Sort");
		FGPUSortPassParameters* PassParameters = GraphBuilder.AllocParameters<FGPUSortPassParameters>();
		{
			PassParameters->RemoteKeySRVs0 = GraphBuilder.CreateSRV(GPUSortKeysBuffer[0], PF_R32_UINT);
			PassParameters->RemoteKeySRVs1 = GraphBuilder.CreateSRV(GPUSortKeysBuffer[1], PF_R32_UINT);
			PassParameters->RemoteKeyUAVs0 = GraphBuilder.CreateUAV(GPUSortKeysBuffer[0], PF_R32_UINT);
			PassParameters->RemoteKeyUAVs1 = GraphBuilder.CreateUAV(GPUSortKeysBuffer[1], PF_R32_UINT);
			PassParameters->RemoteValueSRVs0 = GraphBuilder.CreateSRV(GPUSortValuesBuffer[0], PF_R32_UINT);
			PassParameters->RemoteValueSRVs1 = GraphBuilder.CreateSRV(GPUSortValuesBuffer[1], PF_R32_UINT);
			PassParameters->RemoteValueUAVs0 = GraphBuilder.CreateUAV(GPUSortValuesBuffer[0], PF_R32_UINT);
			PassParameters->RemoteValueUAVs1 = GraphBuilder.CreateUAV(GPUSortValuesBuffer[1], PF_R32_UINT);
		}

		GraphBuilder.AddPass(
			RDG_EVENT_NAME("VGSSplat.SortGPU"),
			PassParameters,
			ERDGPassFlags::Compute,
			[PassParameters, SortElementCount, KeyMask, SortedBufferIndex, FeatureLevel = View.GetFeatureLevel()](FRDGAsyncTask, FRHICommandList& RHICmdList)
			{
				FGPUSortBuffers SortBuffers;
				SortBuffers.RemoteKeySRVs[0] = PassParameters->RemoteKeySRVs0->GetRHI();
				SortBuffers.RemoteKeySRVs[1] = PassParameters->RemoteKeySRVs1->GetRHI();
				SortBuffers.RemoteKeyUAVs[0] = PassParameters->RemoteKeyUAVs0->GetRHI();
				SortBuffers.RemoteKeyUAVs[1] = PassParameters->RemoteKeyUAVs1->GetRHI();
				SortBuffers.RemoteValueSRVs[0] = PassParameters->RemoteValueSRVs0->GetRHI();
				SortBuffers.RemoteValueSRVs[1] = PassParameters->RemoteValueSRVs1->GetRHI();
				SortBuffers.RemoteValueUAVs[0] = PassParameters->RemoteValueUAVs0->GetRHI();
				SortBuffers.RemoteValueUAVs[1] = PassParameters->RemoteValueUAVs1->GetRHI();

				int RetVal = SortGPUBuffers(RHICmdList, SortBuffers, 0, KeyMask, SortElementCount, FeatureLevel);
				check(RetVal == SortedBufferIndex);
			}
		);
	}

	// Tile rasterize
	{
		RDG_EVENT_SCOPE(GraphBuilder, "Raster");
		TShaderMapRef<FTileRasterizeVGSSplatCS> ComputeShader(GetGlobalShaderMap(View.GetShaderPlatform()));
		FTileRasterizeVGSSplatCS::FParameters* PassParameters = GraphBuilder.AllocParameters<FTileRasterizeVGSSplatCS::FParameters>();
		{
			PassParameters->View = ViewUniformBuffer;
			PassParameters->NumSplats = NumSplats;
			PassParameters->ShadedVGSSplatBuffer = GraphBuilder.CreateSRV(ShadedVGSSplatBuffer);
			PassParameters->TileSize = GetTileSize();
			PassParameters->TileDimension = TileDimension;
			PassParameters->NumSplatsPerTileBuffer = GraphBuilder.CreateSRV(NumSplatsPerTileBuffer, PF_R32_UINT);
			PassParameters->SplatOffsetPerTileBuffer = GraphBuilder.CreateSRV(SplatOffsetPerTileBuffer, PF_R32_UINT);
			PassParameters->SplatIndexBuffer = GraphBuilder.CreateSRV(GPUSortValuesBuffer[SortedBufferIndex], PF_R32_UINT);
			PassParameters->FalloffParameters = GetFalloffParameters();
			PassParameters->RWColorTexture = GraphBuilder.CreateUAV(Output.Texture);
		}

		FIntVector GroupCount = FComputeShaderUtils::GetGroupCount(Output.ViewRect.Size(), FTileRasterizeVGSSplatCS::GetThreadGroupSize2D());
		FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("VGSSplat.TileRasterize"), ERDGPassFlags::Compute, ComputeShader, PassParameters, GroupCount);
	}
}

static FMatrix44f BuildTileViewToClip(const FSceneView& View, const FIntRect& ViewRect, const VGSSplat::FRenderTile& Tile)
{
	FMatrix Projection = View.ViewMatrices.GetViewToClip();
	const int32 SortKeyBits = GetSortKeyBits(View.GetShaderPlatform());
	double MinDeviceZ = 0.0;
	double MaxDeviceZ = 1.0;
	if (SortKeyBits < 32)
	{
		const double MaxKey = double((1u << SortKeyBits) - 2u);
		// Applying conservative endpoint rounding
		MinDeviceZ = (double(Tile.MinSortKey) - 4.0) / MaxKey;
		MaxDeviceZ = (double(Tile.MaxSortKey) + 4.0) / MaxKey;
	}
	else
	{
		const uint32 MinKey = Tile.MinSortKey > 0u ? Tile.MinSortKey - 1u : 0u;
		const uint32 MaxKey = Tile.MaxSortKey < MAX_uint32 ? Tile.MaxSortKey + 1u : MAX_uint32;
		MinDeviceZ = 1.0;
		MaxDeviceZ = 0.0;
		const auto IncludeDepthRange = [&](uint32 FirstKey, uint32 LastKey)
		{
			FirstKey = FMath::Max(FirstKey, MinKey);
			LastKey = FMath::Min(LastKey, MaxKey);
			if (FirstKey > LastKey)
			{
				return;
			}

			const FVector4 Clip0 = Projection.TransformFVector4(FVector4(0.0, 0.0, FMath::AsFloat(~FirstKey), 1.0));
			const FVector4 Clip1 = Projection.TransformFVector4(FVector4(0.0, 0.0, FMath::AsFloat(~LastKey), 1.0));
			const double Depth0 = Clip0.W != 0.0 ? Clip0.Z / Clip0.W : 1.0;
			const double Depth1 = Clip1.W != 0.0 ? Clip1.Z / Clip1.W : 1.0;
			MinDeviceZ = FMath::Min3(MinDeviceZ, Depth0, Depth1);
			MaxDeviceZ = FMath::Max3(MaxDeviceZ, Depth0, Depth1);
		};

		// Finite positive depths, plus finite negative depths for orthographic views.
		IncludeDepthRange(0x80800000u, MAX_uint32);
		if (!View.IsPerspectiveProjection())
		{
			IncludeDepthRange(0x00800000u, 0x7fffffffu);
		}
	}

	MinDeviceZ = FMath::Clamp(MinDeviceZ, 0.0, 1.0);
	MaxDeviceZ = FMath::Clamp(MaxDeviceZ, 0.0, 1.0);
	if (MaxDeviceZ <= MinDeviceZ)
	{
		for (int32 Row = 0; Row < 4; ++Row)
		{
			Projection.M[Row][2] = Row == 3 ? -1.0 : 0.0;
		}
		return FMatrix44f(Projection);
	}

	// TODO: Confirm PixelPadding is necessary
	const double PixelPadding = 8.0;
	FVector2D CenterNDC;
	CenterNDC.X = double(Tile.Rect.Min.X + Tile.Rect.Max.X - 2 * ViewRect.Min.X) / ViewRect.Width() - 1.0;
	CenterNDC.Y = 1.0 - double(Tile.Rect.Min.Y + Tile.Rect.Max.Y - 2 * ViewRect.Min.Y) / ViewRect.Height();

	FVector2D ClipScale;
	ClipScale.X = ViewRect.Width() / (Tile.Rect.Width() + 2.0 * PixelPadding);
	ClipScale.Y = ViewRect.Height() / (Tile.Rect.Height() + 2.0 * PixelPadding);

	const FVector ClipOffset(-CenterNDC.X, -CenterNDC.Y, -MinDeviceZ);
	const FVector TileClipScale(ClipScale.X, ClipScale.Y, 1.0 / (MaxDeviceZ - MinDeviceZ));
	const FMatrix TileViewToClip = Projection * FTranslationMatrix(ClipOffset) * FScaleMatrix(TileClipScale);

	return FMatrix44f(TileViewToClip);
}

struct FTileRenderState
{
	VGSSplat::FRenderContext& Context;
	const VGSSplat::FRenderBuffers& RenderBuffers;
	const FScreenPassRenderTarget& RasterTarget;
	VGSSplat::FRenderTile Tile;
	VGSSplat::FStatsSubmission StatsSubmission;
	bool bFirstProxy;
	bool bLastProxy;
	FMatrix44f TileWorldToClip;
	FMatrix44f TileViewToClip;
	uint32 ColorMode; // VGS CHANGE: the shared target's colour space, see FVGSSplatTileColorParameters
};

static FScreenPassRenderTarget CreateSplatScratchTarget(FRDGBuilder& GraphBuilder, const FScreenPassRenderTarget& Output, int32 DownsampleFactor, bool bHWRaster)
{
	const FScreenPassTextureViewport ScratchViewport = GetSplatViewport(Output, DownsampleFactor);
	ETextureCreateFlags ScratchFlags = TexCreate_ShaderResource | TexCreate_RenderTargetable;
	if (!bHWRaster)
	{
		ScratchFlags |= TexCreate_UAV;
	}
	const FRDGTextureDesc ScratchDesc = FRDGTextureDesc::Create2D(
		ScratchViewport.Extent,
		// Transmittance in alpha is required even when SceneColor is RGB-only (eg: lower effects scalability).
		PF_FloatRGBA,
		FClearValueBinding::Black,
		ScratchFlags);
	FRDGTextureRef ScratchTexture = GraphBuilder.CreateTexture(ScratchDesc, TEXT("VGSSplat.SplatScratch"));

	if (!bHWRaster)
	{
		AddClearRenderTargetPass(GraphBuilder, ScratchTexture);
	}
	return FScreenPassRenderTarget(ScratchTexture, ScratchViewport.Rect, ERenderTargetLoadAction::ELoad);
}

static void AddSplatScratchCompositePass(
	FRDGBuilder& GraphBuilder,
	const FSceneView& View,
	const FScreenPassRenderTarget& Output,
	const FScreenPassRenderTarget& ScratchRT,
	bool bBilinear,
	FRHITexture* InverseToneCurveLUTRHI,
	const FVGSSplatRenderProxy* RenderProxy,
	uint32 BlendInSRGB) // VGS CHANGE: what the scratch holds, see VGSSplatInverseToneCurvePostBlend.usf
{
	const bool bApplyInverseTC = InverseToneCurveLUTRHI != nullptr;
	check(!bApplyInverseTC || RenderProxy != nullptr);

	RDG_EVENT_SCOPE(GraphBuilder, "Composite");
	FVGSSplatInverseToneCurvePostBlendPS::FParameters* Params = GraphBuilder.AllocParameters<FVGSSplatInverseToneCurvePostBlendPS::FParameters>();
	Params->RenderTargets[0]           = FRenderTargetBinding(Output.Texture, ERenderTargetLoadAction::ELoad);
	Params->View                       = View.ViewUniformBuffer;
	Params->SplatColor                 = GetScreenPassTextureInput(
		FScreenPassTexture(ScratchRT.Texture, ScratchRT.ViewRect),
		bBilinear ? TStaticSamplerState<SF_Bilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI() : TStaticSamplerState<SF_Point, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI());
	Params->SvPositionToInputTextureUV =
		FScreenTransform::ChangeTextureBasisFromTo(FScreenPassTextureViewport(Output), FScreenTransform::ETextureBasis::TexelPosition, FScreenTransform::ETextureBasis::ViewportUV) *
		FScreenTransform::ChangeTextureBasisFromTo(FScreenPassTextureViewport(ScratchRT.Texture, ScratchRT.ViewRect), FScreenTransform::ETextureBasis::ViewportUV, FScreenTransform::ETextureBasis::TextureUV);
	if (bApplyInverseTC)
	{
		Params->InverseToneCurveLUT        = InverseToneCurveLUTRHI;
		Params->InverseToneCurveLUTSampler = TStaticSamplerState<SF_Trilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
		Params->Strength                   = RenderProxy->InverseToneCurveStrength;
		Params->InverseToneCurveLUTEdge    = static_cast<float>(InverseToneCurveLUTRHI->GetSizeX());
	}
	// VGS CHANGE: the capture's intensity and grade, for a proxy's own scratch; a shared tile
	// scratch has them in every splat's colour already (FVGSSplatTileColorParameters).
	const FVector3f One(1.0f, 1.0f, 1.0f);
	Params->Intensity = RenderProxy ? RenderProxy->Intensity : 1.0f;
	Params->BlendInSRGB = BlendInSRGB;
	Params->Grade = RenderProxy ? RenderProxy->Grade : One;
	Params->Tint = RenderProxy ? RenderProxy->Tint : One;
	Params->GradeActive = (RenderProxy && !(RenderProxy->Grade.Equals(One, 1e-4f) && RenderProxy->Tint.Equals(One, 1e-4f))) ? 1u : 0u;

	FVGSSplatInverseToneCurvePostBlendPS::FPermutationDomain PermutationVector;
	PermutationVector.Set<FVGSSplatInverseToneCurvePostBlendPS::FApplyInverseToneCurve>(bApplyInverseTC);
	TShaderMapRef<FVGSSplatInverseToneCurvePostBlendPS> PixelShader(GetGlobalShaderMap(View.GetShaderPlatform()), PermutationVector);
	FPixelShaderUtils::AddFullscreenPass(
		GraphBuilder,
		GetGlobalShaderMap(View.GetShaderPlatform()),
		RDG_EVENT_NAME("VGSSplat.InverseToneCurvePostBlend.%s",
			bApplyInverseTC ? (RenderProxy->bInvertExpandGamutLUT ? TEXT(".FilmicTC_Full") : TEXT(".FilmicTC")) : TEXT("")),
		PixelShader,
		Params,
		Output.ViewRect,
		TStaticBlendState<CW_RGBA, BO_Add, BF_One, BF_SourceAlpha, BO_Add, BF_Zero, BF_SourceAlpha>::GetRHI());
}

static void RenderProxyInternal(
	FRDGBuilder& GraphBuilder,
	const FSceneView& View,
	TUniformBufferRef<FViewUniformShaderParameters> ViewUniformBuffer,
	int32 DownsampleFactor,
	const FVGSSplatRenderProxy& RenderProxy,
	FRHITexture* ProxyLUTRHI,
	VGSSplat::FRenderStats& RenderStats,
	const FScreenPassRenderTarget& Output,
	FRDGTextureRef SceneDepthTexture,
	FRDGTextureRef SceneVelocityTexture,
	const VGSSplat::FLitTargets* LitTargets = nullptr, // VGS CHANGE: drawn into the GBuffer
	const FTileRenderState* TileState = nullptr)
{
	if (RenderProxy.NumSplats == 0)
	{
		return;
	}
	if (!ensureMsgf(RenderProxy.HasClusters(), TEXT("Nonempty Gaussian Splat proxies require clusters.")))
	{
		return;
	}

	const bool bHWRaster = VGSSplat::IsHardwareRasterization(View.GetShaderPlatform());
	const bool bLit = LitTargets != nullptr; // VGS CHANGE
	const bool bProxyUsesInverseTC = !bLit && ProxyLUTRHI != nullptr && SupportsSplatScratch(bHWRaster);
	// VGS CHANGE: a lit proxy is sorted and blended front to back, as expected depth is.
	const bool bExpectedDepth = bLit || (GetDepthMode(View.GetShaderPlatform()) == EVGSSplatDepthMode::Expected);
	const bool bDownsampled = DownsampleFactor > 1;
	const bool bTiledRendering = TileState != nullptr;
	// VGS CHANGE: always through the scratch target, where splats blend in sRGB values; the
	// post-blend pass makes the result linear. Epic only uses it for the inverse tone curve,
	// expected depth or downsampling. Without scratch support (an RGBA16F render target)
	// the colours are composited as they are, sRGB values taken as linear. Tiles share one
	// scratch target (VGSSplat::Render), composited once.
	const bool bUsesScratch = !bTiledRendering && (SupportsSplatScratch(bHWRaster) || bProxyUsesInverseTC || bExpectedDepth || bDownsampled || bLit);

	FScreenPassRenderTarget ProxyScratchRT;
	if (bUsesScratch)
	{
		// TODO: scissor the scratch + post-blend to the proxy's screen-space bounds
		// rather than the full SceneColor extent. Currently this is one full-screen RT
		// and one full-screen pass per inverse-TC proxy.
		ProxyScratchRT = CreateSplatScratchTarget(GraphBuilder, Output, DownsampleFactor, bHWRaster);
	}

	const FScreenPassRenderTarget& RasterTarget = bTiledRendering ? TileState->RasterTarget : (bUsesScratch ? ProxyScratchRT : Output);

	FRDGBufferRef VGSSplatBuffer = GraphBuilder.RegisterExternalBuffer(RenderProxy.GpuBuffer);
	uint32 NumSplats = RenderProxy.NumSplats;

	// VGS CHANGE: a lit proxy's view-space normals and motion, by shaded slot (VGSSplatShading.usf).
	FRDGBufferRef ShadedNormalBuffer = bLit
		? GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), FMath::Max(NumSplats, 1u)), TEXT("VGSSplat.ShadedNormals"))
		: nullptr;
	FRDGBufferRef ShadedMotionBuffer = GraphBuilder.CreateBuffer(
		FRDGBufferDesc::CreateStructuredDesc(sizeof(FVector2f), bLit ? FMath::Max(NumSplats, 1u) : 1u), TEXT("VGSSplat.ShadedMotion"));

	// Debug pipeline configurations
	const bool bDebug = IsDebug();
	// VGS CHANGE: before 5.9 the GPU-driven pipeline is off outside debug too: without
	// SortGPUBuffersIndirect the sort covers every slot, not the count the GPU compacted, and
	// stale slots displace visible splats (missing, flickering pieces). The production shading
	// permutation hard-codes the GPU-driven path, so the debug permutation runs instead.
	const bool bGpuDrivenPipeline = bHWRaster && VGSSPLAT_ENGINE_5_9 && (!bDebug || VGSSplat::IsGPUDrivenPipeline());
	const bool bShadeDebug = bDebug || !bGpuDrivenPipeline;
	const bool bClusterFrustumCull = bGpuDrivenPipeline && (!bDebug || IsClusterCullingEnabled());
	const bool bShadeFrustumCull = !bDebug || IsFrustumCullingEnabledForShading();
	if (!bGpuDrivenPipeline)
	{
		NumSplats = RenderProxy.GetNumSplats(RenderProxy.GetFinestLODLevel());
	}

	const uint32 SplatIndexOffset = NumSplats <= RenderProxy.GetNumSplats(RenderProxy.GetFinestLODLevel()) ? RenderProxy.FinestResidentSplatOffset : 0;
	VGSSplat::FRenderContext LocalContext = { NumSplats, RenderProxy.NumClusters, NumSplats, RenderProxy.NumClusters, SplatIndexOffset, bGpuDrivenPipeline };
	VGSSplat::FRenderContext& Context = bTiledRendering ? TileState->Context : LocalContext;
	Context.SourceSplatCount = NumSplats;
	Context.SourceClusterCount = RenderProxy.NumClusters;
	Context.SplatIndexOffset = SplatIndexOffset;
	Context.bGPUDriven = bGpuDrivenPipeline;
	Context.Tile = bTiledRendering
		? TileState->Tile
		: VGSSplat::FRenderTile{ RasterTarget.ViewRect, 0, GetSortKeyMask(View.GetShaderPlatform()) };

	VGSSplat::FRenderBuffers LocalRenderBuffers;
	if (!bTiledRendering)
	{
		LocalRenderBuffers = CreateRenderBuffers(GraphBuilder, View, Context, bHWRaster, RasterTarget.Texture->Desc.Extent);
	}
	const VGSSplat::FRenderBuffers& RenderBuffers = bTiledRendering ? TileState->RenderBuffers : LocalRenderBuffers;
	RDG_EVENT_SCOPE(GraphBuilder, "Context(SplatCapacity=%u, ClusterCapacity=%u, BufferBytes=%llu)",
		Context.SplatCapacity, Context.ClusterCapacity, RenderBuffers.GetSizeInBytes());

	FRDGBufferRef ShadedVGSSplatBuffer = RenderBuffers.ShadedSplats;
	FRDGBufferRef SplatCountBuffer = RenderBuffers.SplatCount;
	FRDGBufferRef SortKeyBuffer = RenderBuffers.SortKeys[0];
	FRDGBufferRef SplatIndexBuffer = RenderBuffers.SortValues[0];

	// Cluster culling
	check(uint64(Context.SplatCapacity) + Context.SourceSplatCount <= MAX_uint32);
	FRDGBufferRef ClusterCountBuffer = RenderBuffers.ClusterCount;
	FRDGBufferRef ClusterIndexBuffer = RenderBuffers.ClusterIndices;
	FRDGBufferRef ClusterBuffer = GraphBuilder.RegisterExternalBuffer(RenderProxy.ClusterBuffer);

	FRDGTextureRef DepthMoments = nullptr; // VGS CHANGE: a lit proxy's, for the GBuffer pass
	FRDGTextureRef NormalZ = nullptr;
	if (bTiledRendering || !RasterTarget.ViewRect.IsEmpty())
	{
		RDG_EVENT_SCOPE(GraphBuilder, "Tile");
		if (!bTiledRendering || TileState->bFirstProxy)
		{
			AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(RenderBuffers.Overflow, PF_R32_UINT), 0u);
			AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(RenderBuffers.ReservedSplatCount, PF_R32_UINT), 0u);
		}
		else
		{
			// Rebase on compacted output so attempted reservations cannot accumulate across proxies.
			AddCopyBufferPass(GraphBuilder, RenderBuffers.ReservedSplatCount, SplatCountBuffer);
		}

		AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(ClusterCountBuffer, PF_R32_UINT), 0u);

		{
			RDG_EVENT_SCOPE(GraphBuilder, "Cull");
			TShaderMapRef<FVGSSplatCullClustersCS> ComputeShader(GetGlobalShaderMap(View.GetShaderPlatform()));
			FVGSSplatCullClustersCS::FParameters* PassParameters = GraphBuilder.AllocParameters<FVGSSplatCullClustersCS::FParameters>();
			{
				// Scene
				PassParameters->View = ViewUniformBuffer;
				PassParameters->LocalToWorld = RenderProxy.LocalToWorld;
				if (bTiledRendering)
				{
					PassParameters->TileWorldToClip = TileState->TileWorldToClip;
					PassParameters->TileViewToClip = TileState->TileViewToClip;
				}

				// Cluster info
				PassParameters->EnableFrustumCulling = bClusterFrustumCull ? 1u : 0u;
				PassParameters->NumSplats = Context.SourceSplatCount;
				PassParameters->SplatIndexOffset = Context.SplatIndexOffset;
				PassParameters->NumClusters = Context.SourceClusterCount;
				PassParameters->SplatCapacity = Context.SplatCapacity;
				PassParameters->PointScaleFactor = RenderProxy.PointScaleFactor;
				PassParameters->ClusterBuffer = GraphBuilder.CreateSRV(ClusterBuffer);

				// Tile info
				PassParameters->EnableTile = bTiledRendering ? 1u : 0u;
				// Quantized log-scale rounding and the non-unit decoded quaternion can enlarge the footprint.
				const float QuantizedScaleBound = (RenderProxy.BufferFormat != 0) ? FMath::Exp(0.5f * RenderProxy.ScaleScale.GetAbsMax()) * 1.01f : 1.0f;
				PassParameters->TileScaleBound = FMath::Abs(RenderProxy.PointScaleFactor) * QuantizedScaleBound;

				PassParameters->LOD = !Context.bGPUDriven || RenderProxy.GetNumSplats(RenderProxy.GetFinestLODLevel()) == RenderProxy.NumSplats ? 0 : CVarVGSSplatLOD.GetValueOnRenderThread();
				PassParameters->ErrorThreshold = CVarVGSSplatErrorThreshold.GetValueOnRenderThread();

				// Output
				PassParameters->RWClusterOutputBuffer = GraphBuilder.CreateUAV(ClusterIndexBuffer, PF_R32_UINT);
				PassParameters->RWClusterCount = GraphBuilder.CreateUAV(ClusterCountBuffer, PF_R32_UINT);
				PassParameters->RWReservedSplatCount = GraphBuilder.CreateUAV(RenderBuffers.ReservedSplatCount, PF_R32_UINT);
				PassParameters->RWRenderOverflow = GraphBuilder.CreateUAV(RenderBuffers.Overflow, PF_R32_UINT);
			}

			const FIntVector GroupCount = FComputeShaderUtils::GetGroupCountWrapped(Context.SourceClusterCount, FVGSSplatCullClustersCS::GetThreadGroupSize1D());

			FComputeShaderUtils::AddPass(
				GraphBuilder,
				RDG_EVENT_NAME("VGSSplat.CullClusters"),
				ERDGPassFlags::Compute,
				ComputeShader,
				PassParameters,
				GroupCount);
		}

		// Shade splats
		{
			RDG_EVENT_SCOPE(GraphBuilder, "Shade");
			FRDGBufferRef ShadeIndirectArgs = RenderBuffers.ShadeIndirectArgs;

			{
				FVGSSplatShadeIndirectArgsCS::FParameters* Parameters = GraphBuilder.AllocParameters<FVGSSplatShadeIndirectArgsCS::FParameters>();
				Parameters->ClusterCountBuffer = GraphBuilder.CreateSRV(ClusterCountBuffer, PF_R32_UINT);
				Parameters->DimensionLimit = FUintVector2(GRHIMaxDispatchThreadGroupsPerDimension.X, GRHIMaxDispatchThreadGroupsPerDimension.Y);
				Parameters->RWShadeIndirectArgs = GraphBuilder.CreateUAV(ShadeIndirectArgs, PF_R32_UINT);

				TShaderMapRef<FVGSSplatShadeIndirectArgsCS> ComputeShader(GetGlobalShaderMap(View.GetShaderPlatform()));
				FComputeShaderUtils::AddPass(
					GraphBuilder,
					RDG_EVENT_NAME("VGSSplat.ShadeIndirectArgs"),
					ComputeShader,
					Parameters,
					FIntVector(1, 1, 1));
			}

			if (Context.bGPUDriven && (!bTiledRendering || TileState->bFirstProxy))
			{
				const uint32 SplatCount = 0u;
				AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(SplatCountBuffer, PF_R32_UINT), SplatCount);
			}

			FShadeVGSSplatCS::FPermutationDomain PermutationVector;
			PermutationVector.Set<FShadeVGSSplatCS::FShaderDebug>(bShadeDebug);
			PermutationVector.Set<FShadeVGSSplatCS::FSHDegree>(FMath::Clamp(RenderProxy.SHDegree, 0, 3));
			TShaderMapRef<FShadeVGSSplatCS> ComputeShader(GetGlobalShaderMap(View.GetShaderPlatform()), PermutationVector);
			FShadeVGSSplatCS::FParameters* PassParameters = GraphBuilder.AllocParameters<FShadeVGSSplatCS::FParameters>();

			auto CreateDummyUAV = [&GraphBuilder](const TCHAR* Name)
			{
				return GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(sizeof(uint32), 1), Name), PF_R32_UINT);
			};
			{
				// Scene
				PassParameters->View = ViewUniformBuffer;

				// Debug pipeline configurations
				PassParameters->DebugGpuDrivenPipeline = Context.bGPUDriven ? 1u : 0u;
				PassParameters->DebugFrustumCull = bShadeFrustumCull ? 1u : 0u;
				PassParameters->DebugWriteSortKeys = bHWRaster ? 1u : 0u;

				// Transform
				PassParameters->LocalToWorld = RenderProxy.LocalToWorld;
				PassParameters->WorldToLocal = RenderProxy.WorldToLocal;

				// Splats: scan the source range independently of output capacity.
				PassParameters->NumSplats = Context.SourceSplatCount;
				PassParameters->EnableTile = bTiledRendering ? 1u : 0u;
				PassParameters->TilePixelRect = FVector4f(Context.Tile.Rect.Min.X, Context.Tile.Rect.Min.Y,
					Context.Tile.Rect.Max.X, Context.Tile.Rect.Max.Y);
				PassParameters->TileSortKeys = FUintVector2(Context.Tile.MinSortKey, Context.Tile.MaxSortKey);
				PassParameters->SplatIndexOffset = Context.SplatIndexOffset;
				PassParameters->VGSSplatBuffer = GraphBuilder.CreateSRV(VGSSplatBuffer);

				// Cluster dispatch
				PassParameters->ClusterBuffer = GraphBuilder.CreateSRV(ClusterBuffer);
				PassParameters->ClusterIndexBuffer = GraphBuilder.CreateSRV(ClusterIndexBuffer, PF_R32_UINT);
				PassParameters->ClusterCountBuffer = GraphBuilder.CreateSRV(ClusterCountBuffer, PF_R32_UINT);
				PassParameters->IndirectArgs = ShadeIndirectArgs;

				// Compression
				PassParameters->BufferFormat = RenderProxy.BufferFormat;
				PassParameters->BufferStride = RenderProxy.GpuDataStride;
				PassParameters->ScaleScale = RenderProxy.ScaleScale;
				PassParameters->ScaleBias = RenderProxy.ScaleBias;
				PassParameters->ColorScale = RenderProxy.ColorScale;
				PassParameters->ColorBias = RenderProxy.ColorBias;
				PassParameters->SHScale = RenderProxy.SHScale;
				PassParameters->SHBias = RenderProxy.SHBias;

				// Spherical harmonics
				PassParameters->SHCoordinateSpace = static_cast<uint32>(RenderProxy.SHCoordinateSpace);

				// Per-component overrides
				PassParameters->PointScaleFactor = RenderProxy.PointScaleFactor;
				PassParameters->OpacityScale     = RenderProxy.OpacityScale;

				PassParameters->OpacityThreshold = GetShadingOpacityThreshold();
				PassParameters->CovarianceScale = bHWRaster ? 1.0f / float(DownsampleFactor * DownsampleFactor) : 1.0f;

				// Output
				PassParameters->RWShadedVGSSplatBuffer = GraphBuilder.CreateUAV(ShadedVGSSplatBuffer);
				PassParameters->RWSplatCount = SplatCountBuffer
					? GraphBuilder.CreateUAV(SplatCountBuffer, PF_R32_UINT)
					: CreateDummyUAV(TEXT("VGSSplat.SplatCount.Dummy"));

				PassParameters->RWSortKeys   = bHWRaster ? GraphBuilder.CreateUAV(SortKeyBuffer, PF_R32_UINT)    : CreateDummyUAV(TEXT("VGSSplat.SortKeyBuffer.Dummy"));
				PassParameters->RWSortValues = bHWRaster ? GraphBuilder.CreateUAV(SplatIndexBuffer, PF_R32_UINT) : CreateDummyUAV(TEXT("VGSSplat.SplatIndexBuffer.Dummy"));
				PassParameters->SortKeyFrontToBack = bExpectedDepth ? 1u : 0u;
				PassParameters->SortKeyBits        = GetSortKeyBits(View.GetShaderPlatform());
			}

			// VGS CHANGE: blending in sRGB values, anti-aliased captures, lit proxies' normals and motion
			PassParameters->BlendInSRGB = RenderProxy.bBlendInSRGB ? 1u : 0u;
			PassParameters->Antialiased = RenderProxy.bAntialiased ? 1u : 0u;
			const bool bHasNormals = bLit && RenderProxy.NormalBuffer.IsValid();
			PassParameters->Lit = bLit ? 1u : 0u;
			PassParameters->HasNormals = bHasNormals ? (RenderProxy.bNormalsFaceCamera ? 2u : 1u) : 0u;
			PassParameters->PreviousSplats = GraphBuilder.CreateSRV(RenderProxy.PreviousGpuBuffer.IsValid()
				? GraphBuilder.RegisterExternalBuffer(RenderProxy.PreviousGpuBuffer) : VGSSplatBuffer);
			PassParameters->PreviousLocalToWorld = RenderProxy.PreviousLocalToWorld;
			PassParameters->MotionHistoryValid = RenderProxy.bMotionHistoryValid && !View.bCameraCut ? (RenderProxy.bSplatMotionHistoryValid ? 1u : 2u) : 0u;
			PassParameters->RWShadedMotionBuffer = GraphBuilder.CreateUAV(ShadedMotionBuffer);
			PassParameters->NormalBuffer = bHasNormals
				? GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(RenderProxy.NormalBuffer))
				: GraphBuilder.CreateSRV(GSystemTextures.GetDefaultStructuredBuffer(GraphBuilder, sizeof(uint32)));
			PassParameters->RWShadedNormalBuffer = GraphBuilder.CreateUAV(bLit
				? ShadedNormalBuffer
				: GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), 1), TEXT("VGSSplat.ShadedNormals.Dummy")));

			// VGS CHANGE: in a shared tile target, each splat's colour is made final here (the
			// proxy's grade, inverse tone curve and intensity), as the composite does for a proxy
			// of its own (VGSSplatInverseToneCurvePostBlend.usf).
			SetTileColorParameters(PassParameters->TileColor, bTiledRendering ? TileState->ColorMode : 0u, RenderProxy, ProxyLUTRHI);

			FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("VGSSplat.Shade(Clusters)"), ERDGPassFlags::Compute, ComputeShader, PassParameters, ShadeIndirectArgs, 0);
		}

		// Rasterization
		if (bHWRaster && (!bTiledRendering || TileState->bLastProxy))
		{
			const VGSSplat::FStatsSubmission StatsSubmission = bTiledRendering
				? TileState->StatsSubmission
				: VGSSplat::FStatsSubmission{ 1u, Context.SourceClusterCount, Context.SourceSplatCount };
			const ERenderTargetLoadAction ColorLoadAction = bUsesScratch ? ERenderTargetLoadAction::EClear : ERenderTargetLoadAction::ELoad;
			RasterizeHardware(GraphBuilder, View, ViewUniformBuffer, DownsampleFactor, SceneDepthTexture, SceneVelocityTexture,
				Context, RenderBuffers, RasterTarget, RenderStats, StatsSubmission, ColorLoadAction,
				ShadedNormalBuffer, bLit ? ShadedMotionBuffer : nullptr, bLit ? &DepthMoments : nullptr, bLit ? &NormalZ : nullptr); // VGS CHANGE

			const bool bStochasticDepth = !bLit && RenderBuffers.StochasticDepth != nullptr; // VGS CHANGE: not lit
			if (!bTiledRendering && bStochasticDepth)
			{
				ResolveStochasticDepth(GraphBuilder, View, RenderBuffers.StochasticDepth, SceneDepthTexture, SceneVelocityTexture, RasterTarget.ViewRect);
			}
		}
		else if (!bHWRaster)
		{
			// TODO: Missing indirect dispatch and depth + velocity support
			RasterizeTiledCompute(GraphBuilder, View, ViewUniformBuffer, Context.SplatCapacity, RenderBuffers.ShadedSplats, RasterTarget);
		}
	}

	// VGS CHANGE: a lit proxy goes into the GBuffer instead of being composited.
	if (bLit)
	{
		if (DepthMoments == nullptr)
		{
			return;
		}
		FVGSSplatGBufferPS::FParameters* Params = GraphBuilder.AllocParameters<FVGSSplatGBufferPS::FParameters>();
		Params->View = View.ViewUniformBuffer;
		Params->SplatColorTexture = ProxyScratchRT.Texture;
		Params->DepthMomentsTexture = DepthMoments;
		Params->NormalZTexture = NormalZ;
		Params->Deforming = RenderProxy.bDeforming ? 1u : 0u;
		FRDGTextureRef ReceiverMask = LitTargets->CaptureReceiverMask;
		if (!ReceiverMask)
		{
			ReceiverMask = GraphBuilder.CreateTexture(FRDGTextureDesc::Create2D(Output.Texture->Desc.Extent,
				PF_R32_FLOAT, FClearValueBinding::Black, TexCreate_RenderTargetable | TexCreate_ShaderResource), TEXT("VGSSplat.UnusedReceiverMask"));
		}
		if (!HasBeenProduced(ReceiverMask)) AddClearRenderTargetPass(GraphBuilder, ReceiverMask, FLinearColor::Black);
		Params->RenderTargets[LitTargets->bSubstrateMaterial ? 6 : 5] = FRenderTargetBinding(ReceiverMask, ERenderTargetLoadAction::ELoad);
		if (LitTargets->MixReference) Params->RenderTargets[LitTargets->bSubstrateMaterial ? 7 : 6] = FRenderTargetBinding(LitTargets->MixReference, ERenderTargetLoadAction::ELoad);
		Params->ExpectedDepthScale = GetExpectedDepthScale();
		Params->SmoothingMode = uint32(FMath::Clamp(CVarVGSSplatLitSmoothingMode.GetValueOnRenderThread(), 0, 3));
		Params->SmoothingTolerance = FMath::Max(CVarVGSSplatLitSmoothingTolerance.GetValueOnRenderThread(), 0.0f);
		Params->SmoothingBias = FMath::Max(CVarVGSSplatLitSmoothingBias.GetValueOnRenderThread(), 0.0f);
		Params->BlendInSRGB = RenderProxy.bBlendInSRGB ? 1u : 0u;
		Params->SelfIllumination = RenderProxy.SelfIllumination;
		Params->Intensity = RenderProxy.Intensity;
		Params->Roughness = RenderProxy.Roughness;
		Params->Specular = RenderProxy.Specular;
		Params->MinCoverage = FMath::Clamp(CVarVGSSplatLitMinCoverage.GetValueOnRenderThread(), 0.0f, 1.0f);
		Params->Dither = CVarVGSSplatLitDither.GetValueOnRenderThread() != 0 ? 1u : 0u;
		const float SmoothingOverride = CVarVGSSplatLitNormalSmoothing.GetValueOnRenderThread();
		Params->NormalSmoothing = FMath::Max(SmoothingOverride >= 0.0f ? SmoothingOverride : RenderProxy.NormalSmoothing, 0.0f);
		Params->Grade = RenderProxy.Grade;
		Params->Tint = RenderProxy.Tint;
		Params->GradeActive = (RenderProxy.Grade.Equals(FVector3f(1.0f, 1.0f, 1.0f), 1e-4f) && RenderProxy.Tint.Equals(FVector3f(1.0f, 1.0f, 1.0f), 1e-4f)) ? 0u : 1u;
		Params->InverseToneCurveLUT = ProxyLUTRHI ? ProxyLUTRHI : GBlackVolumeTexture->TextureRHI.GetReference();
		Params->InverseToneCurveLUTSampler = TStaticSamplerState<SF_Trilinear, AM_Clamp, AM_Clamp, AM_Clamp>::GetRHI();
		Params->InverseToneCurveStrength = ProxyLUTRHI ? RenderProxy.InverseToneCurveStrength : 0.0f;
		Params->InverseToneCurveLUTEdge = ProxyLUTRHI ? float(ProxyLUTRHI->GetSizeX()) : 1.0f;
		Params->RenderTargets[0] = FRenderTargetBinding(LitTargets->SceneColor, ERenderTargetLoadAction::ELoad);
		if (LitTargets->bSubstrateMaterial)
		{
			// The order VGSSplatGBuffer.usf writes: the material's first three slices, the top layer.
			for (int32 Slice = 0; Slice < 3; ++Slice)
			{
				Params->RenderTargets[1 + Slice] = FRenderTargetBinding(LitTargets->SubstrateMaterial, ERenderTargetLoadAction::ELoad, 0, int16(Slice));
			}
			Params->RenderTargets[4] = FRenderTargetBinding(LitTargets->SubstrateTopLayer, ERenderTargetLoadAction::ELoad);
			Params->MaterialTextureArrayUAV = LitTargets->SubstrateMaterialUAV;
			Params->MaxBytesPerPixel = LitTargets->SubstrateMaxBytesPerPixel;
			Params->bRoughDiffuse = LitTargets->bSubstrateRoughDiffuse ? 1u : 0u;
		}
		else
		{
			Params->RenderTargets[1] = FRenderTargetBinding(LitTargets->GBufferA, ERenderTargetLoadAction::ELoad);
			Params->RenderTargets[2] = FRenderTargetBinding(LitTargets->GBufferB, ERenderTargetLoadAction::ELoad);
			Params->RenderTargets[3] = FRenderTargetBinding(LitTargets->GBufferC, ERenderTargetLoadAction::ELoad);
		}
		FRDGTextureRef VelocityTarget = LitTargets->SceneVelocity;
		if (!VelocityTarget)
		{
			VelocityTarget = GraphBuilder.CreateTexture(FRDGTextureDesc::Create2D(Output.Texture->Desc.Extent,
				PF_G16R16, FClearValueBinding::Black, TexCreate_RenderTargetable | TexCreate_ShaderResource), TEXT("VGSSplat.UnusedVelocity"));
		}
		if (!HasBeenProduced(VelocityTarget)) AddClearRenderTargetPass(GraphBuilder, VelocityTarget, FLinearColor::Transparent);
		Params->RenderTargets[LitTargets->bSubstrateMaterial ? 5 : 4] = FRenderTargetBinding(VelocityTarget, ERenderTargetLoadAction::ELoad);
		Params->RenderTargets.DepthStencil = FDepthStencilBinding(LitTargets->SceneDepth, ERenderTargetLoadAction::ELoad, ERenderTargetLoadAction::ELoad, FExclusiveDepthStencil::DepthWrite_StencilNop);

		FVGSSplatGBufferPS::FPermutationDomain Permutation;
		Permutation.Set<FVGSSplatGBufferPS::FWriteMix>(LitTargets->MixReference != nullptr);
		TShaderMapRef<FVGSSplatGBufferPS> PixelShader(GetGlobalShaderMap(View.GetShaderPlatform()), Permutation);
		FPixelShaderUtils::AddFullscreenPass(
			GraphBuilder,
			GetGlobalShaderMap(View.GetShaderPlatform()),
			RDG_EVENT_NAME("VGSSplat.GBuffer"),
			PixelShader,
			Params,
			Output.ViewRect,
			nullptr,
			nullptr,
			TStaticDepthStencilState<true, CF_GreaterEqual>::GetRHI());

		// VGS CHANGE: and its motion over the rest of its footprint, for motion blur (EdgeVelocityPS).
		if (LitTargets->SceneVelocity && CVarVGSSplatLitEdgeVelocity.GetValueOnRenderThread() != 0)
		{
			FVGSSplatEdgeVelocityPS::FParameters* EdgeParams = GraphBuilder.AllocParameters<FVGSSplatEdgeVelocityPS::FParameters>();
			EdgeParams->View = View.ViewUniformBuffer;
			EdgeParams->SplatColorTexture = Params->SplatColorTexture;
			EdgeParams->DepthMomentsTexture = Params->DepthMomentsTexture;
			EdgeParams->NormalZTexture = Params->NormalZTexture;
			EdgeParams->ExpectedDepthScale = Params->ExpectedDepthScale;
			EdgeParams->MinCoverage = Params->MinCoverage;
			EdgeParams->Dither = Params->Dither;
			EdgeParams->Deforming = Params->Deforming;
			EdgeParams->RenderTargets[0] = FRenderTargetBinding(LitTargets->SceneVelocity, ERenderTargetLoadAction::ELoad);
			EdgeParams->RenderTargets.DepthStencil = FDepthStencilBinding(LitTargets->SceneDepth, ERenderTargetLoadAction::ELoad, ERenderTargetLoadAction::ELoad, FExclusiveDepthStencil::DepthRead_StencilNop);
			TShaderMapRef<FVGSSplatEdgeVelocityPS> EdgeShader(GetGlobalShaderMap(View.GetShaderPlatform()));
			FPixelShaderUtils::AddFullscreenPass(
				GraphBuilder,
				GetGlobalShaderMap(View.GetShaderPlatform()),
				RDG_EVENT_NAME("VGSSplat.EdgeVelocity"),
				EdgeShader,
				EdgeParams,
				Output.ViewRect,
				nullptr,
				nullptr,
				TStaticDepthStencilState<false, CF_GreaterEqual>::GetRHI());
		}
		return;
	}

	// Post-processing
	if (bUsesScratch)
	{
		AddSplatScratchCompositePass(GraphBuilder, View, Output, ProxyScratchRT, bDownsampled, bProxyUsesInverseTC ? ProxyLUTRHI : nullptr, &RenderProxy,
			RenderProxy.bBlendInSRGB ? 1u : 0u); // VGS CHANGE
	}
}

// VGS CHANGE: lit proxies, drawn into the GBuffer after the base pass.
bool VGSSplat::SupportsLit(const FSceneView& View)
{
	const EShaderPlatform Platform = View.GetShaderPlatform();
	return View.bIsViewInfo
		&& View.GetFeatureLevel() >= ERHIFeatureLevel::SM5
		&& IsHardwareRasterization(Platform)
		&& SupportsSplatScratch(true)
		&& FDataDrivenShaderPlatformInfo::GetSupportsVertexShaderSRVs(Platform)
		&& !IsVertexAttributeFetchEnabled(Platform)
		&& !IsForwardShadingEnabled(Platform);
}

void VGSSplat::RenderLit(
	FRDGBuilder& GraphBuilder,
	const FSceneView& View,
	TConstArrayView<FVGSSplatRenderItem> RenderItems,
	VGSSplat::FRenderStats& RenderStats,
	const FLitTargets& Targets)
{
	RDG_EVENT_SCOPE_STAT(GraphBuilder, VGSSplat, "GaussianSplat.Lit");
	if (View.Family == nullptr || View.Family->Scene == nullptr || RenderItems.IsEmpty()
		|| !Targets.SceneColor || !Targets.SceneDepth
		|| (Targets.bSubstrateMaterial ? (!Targets.SubstrateMaterial || !Targets.SubstrateMaterialUAV || !Targets.SubstrateTopLayer) : (!Targets.GBufferA || !Targets.GBufferB || !Targets.GBufferC)))
	{
		return;
	}
	const FScreenPassRenderTarget Output(Targets.SceneColor, Targets.ViewRect, ERenderTargetLoadAction::ELoad);
	for (const FVGSSplatRenderItem& Item : RenderItems)
	{
		// Full resolution, the base pass's: no downsampling for a lit proxy.
		// The LUT is for the self-illuminated part only (the mix reference); lit colour never takes it.
		RenderProxyInternal(GraphBuilder, View, View.ViewUniformBuffer, 1, *Item.Proxy, Item.InverseToneCurveLUTRHI, RenderStats, Output, Targets.SceneDepth, nullptr, &Targets);
	}
}

void VGSSplat::Render(
	FRDGBuilder& GraphBuilder,
	const FSceneView& View,
	TConstArrayView<FVGSSplatRenderItem> RenderItems,
	VGSSplat::FRenderStats& RenderStats,
	const FScreenPassRenderTarget& Output,
	FRDGTextureRef SceneDepthTexture,
	FRDGTextureRef SceneVelocityTexture)
{
	RDG_EVENT_SCOPE_STAT(GraphBuilder, VGSSplat, "GaussianSplat");

	if (View.Family == nullptr || View.Family->Scene == nullptr || RenderItems.IsEmpty())
	{
		return;
	}

	TUniformBufferRef<FViewUniformShaderParameters> ViewUniformBuffer = View.ViewUniformBuffer;
	FRDGTextureRef DepthTexture = SceneDepthTexture;
	FRDGTextureRef VelocityTexture = SceneVelocityTexture;
	FRDGTextureRef DownsampledSceneDepthTexture = nullptr;

	const int32 DownsampleFactor = View.bIsViewInfo ? GetDownsampleFactor() : 1;
	if (DownsampleFactor > 1)
	{
		const FScreenPassTextureViewport DownsampledViewport = GetSplatViewport(Output, DownsampleFactor);
		ViewUniformBuffer = CreateDownsampledViewUniformBuffer(View, DownsampledViewport);
		DepthTexture = nullptr;
		VelocityTexture = nullptr;

		if (SceneDepthTexture != nullptr && VGSSplat::IsHardwareRasterization(View.GetShaderPlatform()))
		{
			RDG_EVENT_SCOPE(GraphBuilder, "Composite");
			const FRDGTextureDesc DepthDesc = FRDGTextureDesc::Create2D(
				DownsampledViewport.Extent,
				SceneDepthTexture->Desc.Format,
				FClearValueBinding::DepthFar,
				TexCreate_DepthStencilTargetable | TexCreate_ShaderResource);
			DepthTexture = GraphBuilder.CreateTexture(DepthDesc, TEXT("VGSSplat.DownsampledDepth"));

			FVGSSplatDownsampleDepthPS::FParameters* PassParameters = GraphBuilder.AllocParameters<FVGSSplatDownsampleDepthPS::FParameters>();
			PassParameters->SceneDepthTexture = SceneDepthTexture;
			PassParameters->SvPositionToSourcePixel = FScreenTransform(FVector2f(Output.ViewRect.Size()) / FVector2f(DownsampledViewport.Extent), FVector2f(Output.ViewRect.Min));
			PassParameters->SourcePixelMax = Output.ViewRect.Max - FIntPoint(1, 1);
			PassParameters->RenderTargets.DepthStencil = FDepthStencilBinding(DepthTexture, ERenderTargetLoadAction::ENoAction, ERenderTargetLoadAction::ENoAction, FExclusiveDepthStencil::DepthWrite_StencilNop);

			TShaderMapRef<FVGSSplatDownsampleDepthPS> PixelShader(GetGlobalShaderMap(View.GetShaderPlatform()));
			FPixelShaderUtils::AddFullscreenPass(
				GraphBuilder,
				GetGlobalShaderMap(View.GetShaderPlatform()),
				RDG_EVENT_NAME("VGSSplat.DownsampleDepth(%dx)", DownsampleFactor),
				PixelShader,
				PassParameters,
				DownsampledViewport.Rect,
				nullptr,
				nullptr,
				TStaticDepthStencilState<true, CF_Always>::GetRHI());

			if (GetDepthMode(View.GetShaderPlatform()) != EVGSSplatDepthMode::Off)
			{
				DownsampledSceneDepthTexture = GraphBuilder.CreateTexture(DepthDesc, TEXT("VGSSplat.DownsampledSceneDepth"));
				AddCopyTexturePass(GraphBuilder, DepthTexture, DownsampledSceneDepthTexture);
			}
		}
	}

	const int32 TileRenderingMode = CVarVGSSplatTileRendering.GetValueOnRenderThread(); // VGS CHANGE: 2, see the variable
	const bool bRequestTiles = TileRenderingMode != 0;
	const bool bHardwareRaster = VGSSplat::IsHardwareRasterization(View.GetShaderPlatform());
	const bool bDebug = IsDebug();
	const bool bGPUDriven = bHardwareRaster && (!bDebug || VGSSplat::IsGPUDrivenPipeline());
	const EVGSSplatDepthMode DepthMode = GetDepthMode(View.GetShaderPlatform());
	// Splat covariance projection assumes a perspective view, so orthographic footprints can exceed the tile cull bounds.
	// VGS CHANGE: and a scratch target, which the shared target always is (the splats blend in
	// it without pre-exposure, VGSSplatHardwareRasterize.usf).
	bool bTiledRendering = bRequestTiles && bGPUDriven && (DepthMode != EVGSSplatDepthMode::Expected) && View.IsPerspectiveProjection()
		&& SupportsSplatScratch(bHardwareRaster);

	TArray<const FVGSSplatRenderItem*> TileRenderItems;
	uint32 LargestClusterCount = 0;
	uint32 LargestSplatCount = 0;
	uint64 SubmittedSplatCount = 0;
	uint64 SubmittedClusterCount = 0;
	if (bTiledRendering)
	{
		for (const FVGSSplatRenderItem& Item : RenderItems)
		{
			if (Item.Proxy->NumSplats == 0)
			{
				continue;
			}
			if (!ensureMsgf(Item.Proxy->HasClusters(), TEXT("Nonempty Gaussian Splat proxies require clusters.")))
			{
				continue;
			}
			// VGS CHANGE: a proxy's inverse tone curve no longer keeps it out of tiles: it is
			// applied to each splat's colour (FVGSSplatTileColorParameters).
			TileRenderItems.Add(&Item);
			LargestClusterCount = FMath::Max(LargestClusterCount, Item.Proxy->NumClusters);
			LargestSplatCount = FMath::Max(LargestSplatCount, Item.Proxy->GetNumSplats(Item.Proxy->GetFinestLODLevel()));
			SubmittedSplatCount += Item.Proxy->NumSplats;
			SubmittedClusterCount += Item.Proxy->NumClusters;
		}
		bTiledRendering = bTiledRendering && TileRenderItems.Num() > (TileRenderingMode == 2 ? 1 : 0); // VGS CHANGE
	}

	if (TileRenderingMode == 1 && !bTiledRendering) // VGS CHANGE: was bRequestTiles
	{
		static bool bWarnedUnsupportedTiles = false;
		if (!bWarnedUnsupportedTiles)
		{
			UE_LOGF(LogVGSSplat, Warning, "Tile-based rendering is not supported with the current configuration");
			bWarnedUnsupportedTiles = true;
		}
	}

	if (bTiledRendering)
	{
		const int32 SplatBudgetMB = CVarVGSSplatTileSplatBudgetMB.GetValueOnRenderThread();
		const bool bBudgetFromLargestDataSet = SplatBudgetMB < 0;

		constexpr int32 MaxTileSplatBudgetMB = 4096;
		const int32 EffectiveBudgetMB = bBudgetFromLargestDataSet ? MaxTileSplatBudgetMB : FMath::Clamp(SplatBudgetMB, 1, MaxTileSplatBudgetMB);
		const uint64 SplatBudget = uint64(EffectiveBudgetMB) * 1024 * 1024;

		const uint64 SplatCountLimit = bBudgetFromLargestDataSet ? LargestSplatCount : SubmittedSplatCount;
		// Structured shaded records bound the non-typed views; typed uint views (sort pairs, vertex-attribute records) bound the element count.
		const uint64 TypedElementsPerSplat = IsVertexAttributeFetchEnabled(View.GetShaderPlatform()) ? VGSSplatPackedRecordUInt32Count : 1;
		const uint64 MaxSplatsPerBuffer = FMath::Min(
			FMath::Min<uint64>(GRHIGlobals.MaxViewSizeBytesForNonTypedBuffer, MAX_uint32) / sizeof(FPackedShadedVGSSplatData),
			FMath::Min<uint64>(GRHIGlobals.MaxViewDimensionForTypedBuffer, MAX_uint32) / TypedElementsPerSplat);

		const bool bGather = IsVertexAttributeFetchEnabled(View.GetShaderPlatform()) || IsGatherShadedSplatsEnabled(View.GetShaderPlatform());
		const uint32 SplatCapacity = VGSSplat::CalcTileSplatCapacity(SplatBudget, SplatCountLimit, MaxSplatsPerBuffer, bGather);
		const uint32 ClusterCapacity = LargestClusterCount;
		VGSSplat::FRenderContext Context = { 0, 0, SplatCapacity, ClusterCapacity, 0, true };

		const VGSSplat::FStatsSubmission FirstTileStats = {
			uint32(TileRenderItems.Num()),
			uint32(FMath::Min<uint64>(SubmittedClusterCount, MAX_uint32)),
			uint32(FMath::Min<uint64>(SubmittedSplatCount, MAX_uint32)) };

		// Downsampled tiles share one low-res scratch target, composited once after the last tile.
		// VGS CHANGE: always a scratch target, as for a proxy drawn alone. It holds sRGB-encoded
		// values when any proxy blends in sRGB values, else linear ones (FVGSSplatTileColorParameters).
		const bool bDownsampled = DownsampleFactor > 1;
		uint32 TileColorMode = 2u;
		for (const FVGSSplatRenderItem* Item : TileRenderItems)
		{
			TileColorMode = Item->Proxy->bBlendInSRGB ? 1u : TileColorMode;
		}
		FScreenPassRenderTarget TileScratchRT = CreateSplatScratchTarget(GraphBuilder, Output, DownsampleFactor, true);
		AddClearRenderTargetPass(GraphBuilder, TileScratchRT.Texture);
		const FScreenPassRenderTarget& RasterTarget = TileScratchRT;

		const TArray<VGSSplat::FRenderTile> Tiles = VGSSplat::BuildRenderTiles(RasterTarget.ViewRect, CVarVGSSplatTileSubdivisionLevel.GetValueOnRenderThread(), GetSortKeyMask(View.GetShaderPlatform()));
		const VGSSplat::FRenderBuffers RenderBuffers = CreateRenderBuffers(GraphBuilder, View, Context, true, RasterTarget.Texture->Desc.Extent);
		RDG_EVENT_SCOPE(GraphBuilder, "SharedContext(Proxies=%d, SplatCapacity=%u, ClusterCapacity=%u, BufferBytes=%llu)",
			TileRenderItems.Num(), Context.SplatCapacity, Context.ClusterCapacity, RenderBuffers.GetSizeInBytes());

		for (int32 TileIndex = 0; TileIndex < Tiles.Num(); ++TileIndex)
		{
			RDG_EVENT_SCOPE(GraphBuilder, "SharedTile(%d/%d)", TileIndex + 1, Tiles.Num());
			const FMatrix44f TileViewToClip = BuildTileViewToClip(View, RasterTarget.ViewRect, Tiles[TileIndex]);
			const FMatrix44f TileWorldToClip = FMatrix44f(View.ViewMatrices.GetTranslatedViewMatrix()) * TileViewToClip;
			for (int32 ProxyIndex = 0; ProxyIndex < TileRenderItems.Num(); ++ProxyIndex)
			{
				const FVGSSplatRenderItem& Item = *TileRenderItems[ProxyIndex];
				const FTileRenderState TileState = {
					Context,
					RenderBuffers,
					RasterTarget,
					Tiles[TileIndex],
					TileIndex == 0 ? FirstTileStats : VGSSplat::FStatsSubmission(),
					ProxyIndex == 0,
					ProxyIndex + 1 == TileRenderItems.Num(),
					TileWorldToClip,
					TileViewToClip,
					TileColorMode };
				RenderProxyInternal(GraphBuilder, View, ViewUniformBuffer, DownsampleFactor, *Item.Proxy, Item.InverseToneCurveLUTRHI,
					RenderStats, Output, DepthTexture, VelocityTexture, nullptr, &TileState);
			}
		}

		const bool bStochasticDepth = RenderBuffers.StochasticDepth != nullptr;
		if (bStochasticDepth && !Tiles.IsEmpty())
		{
			ResolveStochasticDepth(GraphBuilder, View, RenderBuffers.StochasticDepth, DepthTexture, VelocityTexture, RasterTarget.ViewRect);
		}

		// VGS CHANGE: always (see TileScratchRT); 2 tells the composite the values are encoded.
		AddSplatScratchCompositePass(GraphBuilder, View, Output, TileScratchRT, bDownsampled, nullptr, nullptr, TileColorMode == 1u ? 2u : 0u);
	}
	else
	{
		for (const FVGSSplatRenderItem& Item : RenderItems)
		{
			RenderProxyInternal(GraphBuilder, View, ViewUniformBuffer, DownsampleFactor, *Item.Proxy, Item.InverseToneCurveLUTRHI,
				RenderStats, Output, DepthTexture, VelocityTexture);
		}
	}

	if (DownsampledSceneDepthTexture != nullptr)
	{
		RDG_EVENT_SCOPE(GraphBuilder, "Composite");
		const bool bVelocity = IsVelocityEnabled()
			&& SceneVelocityTexture != nullptr
			&& EnumHasAnyFlags(SceneVelocityTexture->Desc.Flags, TexCreate_RenderTargetable);

		FVGSSplatUpsampleDepthPS::FParameters* PassParameters = GraphBuilder.AllocParameters<FVGSSplatUpsampleDepthPS::FParameters>();
		PassParameters->SplatDepthTexture = DepthTexture;
		PassParameters->SceneDepthTexture = DownsampledSceneDepthTexture;
		PassParameters->SvPositionToDownsampledPixel = (FScreenTransform::Identity - Output.ViewRect.Min) * (FVector2f(DepthTexture->Desc.Extent) / FVector2f(Output.ViewRect.Size()));
		if (bVelocity)
		{
			PassParameters->RenderTargets[0] = FRenderTargetBinding(SceneVelocityTexture, ERenderTargetLoadAction::ELoad);
		}
		PassParameters->RenderTargets.DepthStencil = FDepthStencilBinding(SceneDepthTexture, ERenderTargetLoadAction::ELoad, ERenderTargetLoadAction::ENoAction, FExclusiveDepthStencil::DepthWrite_StencilNop);

		FVGSSplatUpsampleDepthPS::FPermutationDomain PermutationVector;
		PermutationVector.Set<FVGSSplatUpsampleDepthPS::FWriteVelocity>(bVelocity);
		TShaderMapRef<FVGSSplatUpsampleDepthPS> PixelShader(GetGlobalShaderMap(View.GetShaderPlatform()), PermutationVector);
		FPixelShaderUtils::AddFullscreenPass(
			GraphBuilder,
			GetGlobalShaderMap(View.GetShaderPlatform()),
			RDG_EVENT_NAME("VGSSplat.UpsampleDepth(%dx)", DownsampleFactor),
			PixelShader,
			PassParameters,
			Output.ViewRect,
			nullptr,
			nullptr,
			TStaticDepthStencilState<true, CF_GreaterEqual>::GetRHI());
	}
}

#if WITH_DEV_AUTOMATION_TESTS
#include "Misc/AutomationTest.h"
#include "RHIGPUReadback.h"

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVGSSplatMixTest, VGSSPLAT_PLUGIN_NAME TEXT(".Lighting.SelfIlluminationMix"),
 EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FVGSSplatMixTest::RunTest(const FString&)
{
 TArray<FLinearColor> Values;
 ENQUEUE_RENDER_COMMAND(FVGSTestSelfIlluminationMix)([&Values](FRHICommandListImmediate& RHICmdList)
 {
  for (int32 Case = 0; Case < 4; ++Case)
  {
   FRDGBuilder Graph(RHICmdList);
   auto Target = [&Graph](EPixelFormat Format, const TCHAR* Name, FLinearColor Clear)
   {
    auto* T = Graph.CreateTexture(FRDGTextureDesc::Create2D(FIntPoint(4), Format,
     FClearValueBinding(Clear), TexCreate_RenderTargetable | TexCreate_ShaderResource), Name);
    AddClearRenderTargetPass(Graph, T, Clear);
    return T;
   };
   const float Amount = Case == 0 ? 0.0f : Case == 1 ? 0.5f : 1.0f;
   auto* Color = Target(PF_FloatRGBA, TEXT("VGS.Test.Lit"), FLinearColor(2.0f, 0.2f, 0.1f, 0.6f));
   auto* Reference = Target(PF_FloatRGBA, TEXT("VGS.Test.Unlit"), FLinearColor(0.5f, 2.0f, 4.0f, Amount));
   auto* Depth = Target(PF_R32_FLOAT, TEXT("VGS.Test.Depth"), FLinearColor(0.75f, 0, 0, 0));
   auto* SavedDepth = Target(PF_R32_FLOAT, TEXT("VGS.Test.SavedDepth"), FLinearColor(Case == 3 ? 0.5f : 0.75f, 0, 0, 0));
   auto* P = Graph.AllocParameters<FVGSSplatMixPS::FParameters>();
   P->MixReference = Reference; P->MixDepth = SavedDepth; P->SceneDepth = Depth;
   P->RenderTargets[0] = FRenderTargetBinding(Color, ERenderTargetLoadAction::ELoad);
   TShaderMapRef<FVGSSplatMixPS> Shader(GetGlobalShaderMap(GMaxRHIFeatureLevel));
   FPixelShaderUtils::AddFullscreenPass(Graph, GetGlobalShaderMap(GMaxRHIFeatureLevel),
    RDG_EVENT_NAME("VGS.Test.HDRMix"), Shader, P, FIntRect(0, 0, 4, 4),
    TStaticBlendState<CW_RGB, BO_Add, BF_SourceAlpha, BF_InverseSourceAlpha>::GetRHI());
   FRHIGPUTextureReadback Readback(TEXT("VGS.Test.Mix"));
   AddEnqueueCopyPass(Graph, &Readback, Color);
   Graph.Execute();
   RHICmdList.SubmitAndBlockUntilGPUIdle();
   RHICmdList.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
   if (!Readback.IsReady()) continue;
   int32 Pitch = 0;
   const auto* Pixels = static_cast<const FFloat16Color*>(Readback.Lock(Pitch));
   Values.Add(Pixels[2 * Pitch + 2].GetFloats());
   Readback.Unlock();
  }
 });
 FlushRenderingCommands();
 if (!TestEqual(TEXT("GPU readbacks"), Values.Num(), 4)) return false;
 const FLinearColor Lit(2.0f, 0.2f, 0.1f, 0.6f), Unlit(0.5f, 2.0f, 4.0f, 0.6f);
 TestTrue(TEXT("Zero preserves full lighting"), Values[0].Equals(Lit, 0.003f));
 TestTrue(TEXT("Half is an HDR lerp of all lighting, not an additive emissive"), Values[1].Equals(FMath::Lerp(Lit, Unlit, 0.5f), 0.003f));
 TestTrue(TEXT("One preserves original HDR color and scene alpha"), Values[2].Equals(Unlit, 0.003f));
 TestTrue(TEXT("A replaced surface is not blended"), Values[3].Equals(Lit, 0.003f));
 return true;
}
#endif
