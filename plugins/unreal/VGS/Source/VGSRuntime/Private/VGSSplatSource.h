#pragma once

#include "CoreMinimal.h"
#include "VGSSplatRenderPipeline.h" // FVGSSplatRenderProxy (VGSSplatRenderer, the copy of Epic's renderer)
#include "VGSSplatShadowVertexFactory.h" // VGSSplatRenderer
#include "RenderGraphResources.h"
#include "VGSSplatLayout.h"

class FRDGBuilder;
class FSceneView;
class FPrimitiveSceneProxy;
class FMeshElementCollector;

/** One decoded instant, already in the renderer's layout. Built on the game thread, read on the render thread. */
struct FVGSPackedFrame
{
	TArray<uint8> Bytes;
	uint32 NumSplats = 0;
	uint32 Stride = 0;
	int32 SHDegree = 0;
	bool bQuantized = false;
	vgsunreal::Quantization Quantization = {};
	/** Runs of the records with their boxes, which the renderer needs (VGSSplatLayout.h). */
	std::vector<vgsunreal::ClusterRecord> Clusters;
	double Seconds = 0.0;
};

using FVGSPackedFrameRef = TSharedPtr<const FVGSPackedFrame, ESPMode::ThreadSafe>;

namespace VGS { class FPackedChunk; }
using FVGSPackedChunkRef = TSharedPtr<const VGS::FPackedChunk, ESPMode::ThreadSafe>;

/**
 * One instant of a packed capture, for VGSPacked.usf to evaluate on the GPU: its chunk,
 * uploaded once, and what changes per frame - where the instant falls in the chunk, the
 * basis at it, and the component's intensity and density.
 */
struct FVGSGpuFrame
{
	FVGSPackedChunkRef Chunk;
	uint32 Frame = 0;
	float Alpha = 0.0f;
	float Normalized = 0.0f;
	TArray<FVector4f> Basis;
	float Gain = 1.0f;
	float DcOffset = 0.0f;
	bool bThinned = false;
	uint32 DensityThreshold = MAX_uint32;
	float DensityExponent = 1.0f;
	double Seconds = 0.0;
};

using FVGSGpuFrameRef = TSharedPtr<const FVGSGpuFrame, ESPMode::ThreadSafe>;

/** What the component says about itself every tick: where it is and how to draw. */
struct FVGSRenderState
{
	FMatrix44f LocalToWorld = FMatrix44f::Identity; // capture axes and metres to world
	FMatrix44f WorldToLocal = FMatrix44f::Identity;
	FBox3f LocalBounds = FBox3f(EForceInit::ForceInit); // in the capture's space
	bool bVisible = true;
	float PointScaleFactor = 1.0f;
	float OpacityScale = 1.0f;
	float InverseToneCurveStrength = 0.0f;
	bool bInvertExpandGamut = true;
	float Intensity = 1.0f;
	bool bBlendInSRGB = true;
	FVector3f Grade = FVector3f(1.0f, 1.0f, 1.0f); // gamma, contrast, saturation
	FVector3f Tint = FVector3f(1.0f, 1.0f, 1.0f); // sRGB values
	bool bLit = false;
	float SelfIllumination = 0.1f;
	float Roughness = 0.8f;
	float Specular = 0.5f;
	float NormalSmoothing = 2.0f;
	bool bAntialiased = false; // trained with anti-aliasing: opacity compensation when drawn
	/** For the shadow casters: capture axes and metres to the component's, and how they cast. */
	FMatrix44f CaptureToComponent = FMatrix44f::Identity;
	float ShadowInset = 3.0f; // cm
	bool bCastShadow = true;
};

/**
 * A capture as the Gaussian Splat renderer sees it: a source of splats with no
 * component of Epic's behind it, which is what VGSSplat::RegisterExternalProxySource is for
 * (the copy of Epic's GaussianSplat::RegisterExternalProxySource, which Niagara uses).
 *
 * Render thread only, apart from construction. The renderer calls Prepare at the start of
 * every view family, before shadow depths: the first call of a frame uploads or evaluates a
 * new instant if the game thread sent one, and points the shadow casters at it. Then Collect
 * once per view, inside its post-process pass (or the lit pass), which appends the one proxy
 * this object owns (and uploads, if no Prepare came first). The bindings are made with
 * CreateSP and expire with this object, so the component releases its reference on the
 * render thread and nothing has to unregister.
 */
class FVGSSplatSource : public TSharedFromThis<FVGSSplatSource, ESPMode::ThreadSafe>
{
public:
	~FVGSSplatSource();

	void SetState_RenderThread(const FVGSRenderState& State);
	void SetFrame_RenderThread(FVGSPackedFrameRef Frame);
	void SetGpuFrame_RenderThread(FVGSGpuFrameRef Frame);

	void Prepare_RenderThread(FRDGBuilder& GraphBuilder);
	void Collect_RenderThread(FRDGBuilder& GraphBuilder, const FSceneView& View, TArray<const FVGSSplatRenderProxy*>& OutProxies);

	/** The instant's splats as shadow casters, for the component's scene proxy (FVGSCaptureSceneProxy). */
	void AddShadowMeshes_RenderThread(const FPrimitiveSceneProxy& SceneProxy, const FSceneView& View, int32 ViewIndex, FMeshElementCollector& Collector, bool bReverseCulling) const;

private:
	/** Uploads or evaluates the instant the game thread sent, if any; true if it did. */
	bool Advance_RenderThread(FRDGBuilder& GraphBuilder);
	void UpdateShadows_RenderThread(FRDGBuilder& GraphBuilder);
	void Upload_RenderThread(FRDGBuilder& GraphBuilder, const FVGSPackedFrameRef& Frame);
	void Evaluate_RenderThread(FRDGBuilder& GraphBuilder, const FVGSGpuFrameRef& Frame);
	void UploadChunk_RenderThread(FRDGBuilder& GraphBuilder, const FVGSPackedChunkRef& Chunk);
	void SetLayout(uint32 NumSplats, int32 SHDegree, uint32 Stride, bool bQuantized, const vgsunreal::Quantization* Quantization);
	void UploadChunkClusters_RenderThread(FRDGBuilder& GraphBuilder, const FVGSPackedChunkRef& Chunk);

	FVGSSplatRenderProxy Proxy;
	FVGSRenderState State;

	/** Sent by the game thread and not uploaded yet: one or the other. */
	FVGSPackedFrameRef PendingFrame;
	FVGSGpuFrameRef PendingGpuFrame;

	/** The packed chunk on the GPU, as VGSPacked.usf reads it; replaced when the serial changes. */
	struct FChunkBuffers
	{
		uint64 Serial = 0;
		TRefCountPtr<FRDGPooledBuffer> SplatA, SplatB, SplatC, ShStatic, ShTemporal, PositionTerms,
			RotationTerms, PositionSamples, RotationSamples, Books, Luts, Normals;
		/** A lossy capture's chunk (encoding 3): tracks and their coefficients instead. */
		TRefCountPtr<FRDGPooledBuffer> Tracks, TrackCoefs;
		/**
		 * The chunk's clusters (vgsb_packed_chunk::cluster_records, cluster_ranges): the record
		 * each slot of SplatBuffer holds, and each cluster's slots. A capture written without
		 * clusters gets runs of RecordsPerCluster records in their stored order instead.
		 */
		TRefCountPtr<FRDGPooledBuffer> ClusterRecords, ClusterRanges;
		uint32 NumClusters = 0;
		bool bClusterRecords = false;
		bool bLossy = false;
		bool bHasNormals = false;
	};
	FChunkBuffers ChunkBuffers;

	/** The instant on the GPU, kept for the frames of the game where the capture does not move on. */
	TRefCountPtr<FRDGPooledBuffer> SplatBuffer;
	TRefCountPtr<FRDGPooledBuffer> SpareSplatBuffer;
	uint64 HistoryFrame = MAX_uint64;
	FMatrix44f LastRenderedTransform = FMatrix44f::Identity;
	uint32 UploadedSplats = 0;
	/** Each record's normal, beside SplatBuffer; null when the capture carries none. */
	TRefCountPtr<FRDGPooledBuffer> NormalBuffer;
	/** The instant's clusters, as the renderer reads them, and their boxes for the shadow passes. */
	TRefCountPtr<FRDGPooledBuffer> ClusterBuffer;
	TRefCountPtr<FRDGPooledBuffer> ClusterBoxBuffer;
	TRefCountPtr<FRDGPooledBuffer> ShadowDummyBoxes; // for the shadow passes when there are no boxes
	uint32 NumClusters = 0;

	/** Draws the instant into shadow depth maps; made on the first Prepare. */
	TUniquePtr<FVGSSplatShadowVertexFactory> ShadowVertexFactory;
};
