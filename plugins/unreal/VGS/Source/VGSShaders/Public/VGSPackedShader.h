#pragma once

#include "CoreMinimal.h"
#include "GlobalShader.h"
#include "ShaderParameterStruct.h"

/**
 * Evaluates a packed VGS chunk at one instant into the float records Epic's Gaussian Splat
 * renderer reads (Shaders/Private/VGSPacked.usf says how). One thread per record.
 */
class FVGSPackedEvaluateCS : public FGlobalShader
{
	DECLARE_EXPORTED_GLOBAL_SHADER(FVGSPackedEvaluateCS, VGSSHADERS_API);
	SHADER_USE_PARAMETER_STRUCT(FVGSPackedEvaluateCS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint4>, SplatA)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint4>, SplatB)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint4>, SplatC)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, ShStatic)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, ShTemporal)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint2>, PositionTerms)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, RotationTerms)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint2>, PositionSamples)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, RotationSamples)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, Books)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float2>, Luts)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, Basis)
		SHADER_PARAMETER(uint32, Splats)
		SHADER_PARAMETER(uint32, Samples)
		SHADER_PARAMETER(uint32, Frame)
		SHADER_PARAMETER(uint32, GroupCount)
		SHADER_PARAMETER(uint32, ShPlanes)
		SHADER_PARAMETER(uint32, ShCoefficients)
		SHADER_PARAMETER(uint32, EntriesStatic)
		SHADER_PARAMETER(uint32, EntriesTemporal)
		SHADER_PARAMETER(uint32, Sh0Stride)
		SHADER_PARAMETER(uint32, OpacityStride)
		SHADER_PARAMETER(uint32, BooksTemporal)
		SHADER_PARAMETER(FIntVector4, BasisOffset)
		SHADER_PARAMETER(float, Alpha)
		SHADER_PARAMETER(float, Normalized)
		SHADER_PARAMETER_ARRAY(FVector4f, GroupA, [8])
		SHADER_PARAMETER_ARRAY(FVector4f, GroupB, [8])
		SHADER_PARAMETER(float, Gain)
		SHADER_PARAMETER(float, DcOffset)
		SHADER_PARAMETER(uint32, Thinned)
		SHADER_PARAMETER(uint32, DensityThreshold)
		SHADER_PARAMETER(float, DensityExponent)
		SHADER_PARAMETER(uint32, SplatStride)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWByteAddressBuffer, RWSplatBuffer)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, ClusterRecords) // the record each slot holds
		SHADER_PARAMETER(uint32, HasClusterRecords)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, Normals)
		SHADER_PARAMETER(uint32, HasNormals)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, RWNormalBuffer)
	END_SHADER_PARAMETER_STRUCT()

	static constexpr int32 ThreadGroupSize = 64;

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters);
	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment);
};

/**
 * The same for a lossy capture (encoding 3: bones and tracks), whose chunks hold tracks
 * instead (Shaders/Private/VGSTracks.usf says how). One thread per track.
 */
class FVGSTracksEvaluateCS : public FGlobalShader
{
	DECLARE_EXPORTED_GLOBAL_SHADER(FVGSTracksEvaluateCS, VGSSHADERS_API);
	SHADER_USE_PARAMETER_STRUCT(FVGSTracksEvaluateCS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint4>, Tracks)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float>, TrackCoefs)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, Books)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<float4>, Basis)
		SHADER_PARAMETER(uint32, Splats)
		SHADER_PARAMETER(uint32, Bones)
		SHADER_PARAMETER(uint32, Frame)
		SHADER_PARAMETER(uint32, ShCoefficients)
		SHADER_PARAMETER(FIntVector4, SplinesA)
		SHADER_PARAMETER(FIntVector4, SplinesB)
		SHADER_PARAMETER(float, Alpha)
		SHADER_PARAMETER(float, Gain)
		SHADER_PARAMETER(float, DcOffset)
		SHADER_PARAMETER(uint32, Thinned)
		SHADER_PARAMETER(uint32, DensityThreshold)
		SHADER_PARAMETER(float, DensityExponent)
		SHADER_PARAMETER(uint32, SplatStride)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWByteAddressBuffer, RWSplatBuffer)
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint>, ClusterRecords) // the record each slot holds
		SHADER_PARAMETER(uint32, HasClusterRecords)
		SHADER_PARAMETER(uint32, HasNormals)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<uint>, RWNormalBuffer)
	END_SHADER_PARAMETER_STRUCT()

	static constexpr int32 ThreadGroupSize = 64;

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters);
	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment);
};

/**
 * The renderer's clusters (FVGSSplatCluster) for an evaluated instant: each cluster's box
 * around the splats alive in it, reaching as far as Epic's cluster builder reaches (its
 * largest scale times BoundsScale), with no records counted when none is alive, so the
 * renderer culls, bins and shades nothing of it (Shaders/Private/VGSClusterBounds.usf).
 * One thread group per cluster.
 */
class FVGSClusterBoundsCS : public FGlobalShader
{
	DECLARE_EXPORTED_GLOBAL_SHADER(FVGSClusterBoundsCS, VGSSHADERS_API);
	SHADER_USE_PARAMETER_STRUCT(FVGSClusterBoundsCS, FGlobalShader);

	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER_RDG_BUFFER_SRV(StructuredBuffer<uint2>, ClusterRanges) // first slot, count
		SHADER_PARAMETER_RDG_BUFFER_SRV(ByteAddressBuffer, Splats)
		SHADER_PARAMETER(uint32, SplatStride)
		SHADER_PARAMETER(uint32, Clusters)
		SHADER_PARAMETER(float, BoundsScale)
		SHADER_PARAMETER_RDG_BUFFER_UAV(RWStructuredBuffer<FVGSClusterRecord>, RWClusters)
	END_SHADER_PARAMETER_STRUCT()

	static constexpr int32 ThreadGroupSize = 64;

	static bool ShouldCompilePermutation(const FGlobalShaderPermutationParameters& Parameters);
	static void ModifyCompilationEnvironment(const FGlobalShaderPermutationParameters& Parameters, FShaderCompilerEnvironment& OutEnvironment);
};
