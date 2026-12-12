#include "VGSSplatSource.h"
#include "VGSPackedShader.h"
#include "VGSPlayer.h"
#include "VGSStats.h"
#include "VGSSplatCluster.h" // VGSSplatRenderer

#include "GlobalShader.h"
#include "PrimitiveSceneProxy.h"
#include "RenderGraphBuilder.h"
#include "RenderGraphUtils.h"
#include "SceneView.h"

DECLARE_CYCLE_STAT(TEXT("Queue upload (render thread)"), STAT_VGS_Upload, STATGROUP_VGS);
DECLARE_MEMORY_STAT(TEXT("Uploaded per frame"), STAT_VGS_UploadBytes, STATGROUP_VGS);
DECLARE_CYCLE_STAT(TEXT("Evaluate packed (render thread)"), STAT_VGS_Evaluate, STATGROUP_VGS);
DECLARE_DWORD_COUNTER_STAT(TEXT("Packed chunks uploaded"), STAT_VGS_ChunkUploads, STATGROUP_VGS);

namespace
{
	/**
	 * Buffers are sized in whole mebibytes: the number of live splats changes from one
	 * instant to the next, and RDG's pool only hands back a buffer of the same size, so
	 * exact sizes would allocate a new one on almost every frame. An upload may be smaller
	 * than its buffer.
	 */
	constexpr uint32 BufferGranularity = 1u << 20;
}

void FVGSSplatSource::SetState_RenderThread(const FVGSRenderState& InState)
{
	check(IsInRenderingThread());
	State = InState;
}

void FVGSSplatSource::SetFrame_RenderThread(FVGSPackedFrameRef Frame)
{
	check(IsInRenderingThread());
	PendingFrame = MoveTemp(Frame);
	PendingGpuFrame.Reset(); // the latest of either kind wins
}

void FVGSSplatSource::SetGpuFrame_RenderThread(FVGSGpuFrameRef Frame)
{
	check(IsInRenderingThread());
	PendingGpuFrame = MoveTemp(Frame);
	PendingFrame.Reset();
}

void FVGSSplatSource::SetLayout(uint32 NumSplats, int32 SHDegree, uint32 Stride, bool bQuantized, const vgsunreal::Quantization* Quantization)
{
	Proxy.NumSplats = NumSplats;
	// No levels of detail: every splat is level 0.
	Proxy.LODSplatCounts = { NumSplats };
	Proxy.FinestLODLevel = 0;
	Proxy.FinestResidentSplatOffset = 0;
	Proxy.SHDegree = SHDegree;
	Proxy.GpuDataStride = Stride;
	Proxy.BufferFormat = bQuantized ? 1u : 0u;
	if (bQuantized && Quantization)
	{
		const vgsunreal::Quantization& Q = *Quantization; // positions: their clusters' boxes
		Proxy.ScaleScale = FVector3f(Q.scaleScale[0], Q.scaleScale[1], Q.scaleScale[2]);
		Proxy.ScaleBias = FVector3f(Q.scaleBias[0], Q.scaleBias[1], Q.scaleBias[2]);
		Proxy.ColorScale = FVector4f(Q.colorScale[0], Q.colorScale[1], Q.colorScale[2], Q.colorScale[3]);
		Proxy.ColorBias = FVector4f(Q.colorBias[0], Q.colorBias[1], Q.colorBias[2], Q.colorBias[3]);
		Proxy.SHScale = FVector3f(Q.shScale[0], Q.shScale[1], Q.shScale[2]);
		Proxy.SHBias = FVector3f(Q.shBias[0], Q.shBias[1], Q.shBias[2]);
	}
	else
	{
		Proxy.ScaleScale = Proxy.SHScale = FVector3f::One();
		Proxy.ScaleBias = Proxy.SHBias = FVector3f::Zero();
		Proxy.ColorScale = FVector4f::One();
		Proxy.ColorBias = FVector4f::Zero();
	}
}

void FVGSSplatSource::UploadChunk_RenderThread(FRDGBuilder& GraphBuilder, const FVGSPackedChunkRef& ChunkRef)
{
	const vgsb_packed_chunk& C = ChunkRef->Get();
	INC_DWORD_STAT(STAT_VGS_ChunkUploads);

	// Straight from the bridge's arrays, which the chunk reference keeps alive until RDG has
	// copied them. Sizes change from chunk to chunk, and once a chunk the pool's churn is
	// nothing.
	const auto Upload = [&GraphBuilder, &ChunkRef](const TCHAR* Name, uint32 Stride, const void* Data, uint64 Words, uint32 WordsPerElement)
	{
		const uint32 Elements = uint32(FMath::Max<uint64>(Words / WordsPerElement, 1));
		FRDGBufferRef Buffer = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(Stride, Elements), Name);
		if (Data && Words >= WordsPerElement)
		{
			GraphBuilder.QueueBufferUpload(Buffer, Data, uint64(Elements) * Stride, [Keep = ChunkRef](const void*) {});
		}
		else
		{
			AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(Buffer), 0u);
		}
		return GraphBuilder.ConvertToExternalBuffer(Buffer);
	};
	const uint64 Splats = C.splats;
	UploadChunkClusters_RenderThread(GraphBuilder, ChunkRef);
	ChunkBuffers.bLossy = C.encoding == 3;
	if (ChunkBuffers.bLossy)
	{
		// Tracks, their coefficients and the SH palette; the normals ride in the track words.
		ChunkBuffers.Tracks = Upload(TEXT("VGS.Tracks"), 16, C.tracks, C.track_words, 4);
		ChunkBuffers.TrackCoefs = Upload(TEXT("VGS.TrackCoefs"), 4, C.track_coefs, C.track_coef_floats, 1);
		ChunkBuffers.Books = Upload(TEXT("VGS.Books"), 16, C.books, C.book_floats, 4);
		ChunkBuffers.bHasNormals = false;
		for (uint64 T = 0; C.tracks && T < Splats && !ChunkBuffers.bHasNormals; ++T)
		{
			ChunkBuffers.bHasNormals = (C.tracks[T * 16 + 15] & 0x10000u) != 0u;
		}
		ChunkBuffers.Serial = C.serial;
		return;
	}
	ChunkBuffers.SplatA = Upload(TEXT("VGS.SplatA"), 16, C.splat_a, Splats * 4, 4);
	ChunkBuffers.SplatB = Upload(TEXT("VGS.SplatB"), 16, C.splat_b, Splats * 4, 4);
	ChunkBuffers.SplatC = Upload(TEXT("VGS.SplatC"), 16, C.splat_c, Splats * 4, 4);
	ChunkBuffers.ShStatic = Upload(TEXT("VGS.ShStatic"), 4, C.sh_static, C.sh_words, 1);
	ChunkBuffers.ShTemporal = Upload(TEXT("VGS.ShTemporal"), 4, C.sh_temporal, C.sh_words, 1);
	ChunkBuffers.PositionTerms = Upload(TEXT("VGS.PositionTerms"), 8, C.position_terms, C.position_term_words, 2);
	ChunkBuffers.RotationTerms = Upload(TEXT("VGS.RotationTerms"), 4, C.rotation_terms, C.rotation_term_words, 1);
	ChunkBuffers.PositionSamples = Upload(TEXT("VGS.PositionSamples"), 8, C.position_samples, C.position_sample_words, 2);
	ChunkBuffers.RotationSamples = Upload(TEXT("VGS.RotationSamples"), 4, C.rotation_samples, C.rotation_sample_words, 1);
	ChunkBuffers.Books = Upload(TEXT("VGS.Books"), 16, C.books, C.book_floats, 4);
	ChunkBuffers.Luts = Upload(TEXT("VGS.Luts"), 8, C.luts, C.lut_floats, 2);
	ChunkBuffers.bHasNormals = C.normals != nullptr && C.normal_words >= Splats;
	ChunkBuffers.Normals = Upload(TEXT("VGS.Normals"), 4, ChunkBuffers.bHasNormals ? C.normals : nullptr, ChunkBuffers.bHasNormals ? C.normal_words : 0, 1);
	ChunkBuffers.Serial = C.serial;
}

void FVGSSplatSource::UploadChunkClusters_RenderThread(FRDGBuilder& GraphBuilder, const FVGSPackedChunkRef& ChunkRef)
{
	const vgsb_packed_chunk& C = ChunkRef->Get();
	const uint64 Splats = C.splats;
	if (C.clusters > 0 && C.cluster_ranges && C.cluster_records && C.clusters <= Splats)
	{
		// Written by the encoder (FORMAT.md, Clusters): neighbouring records, so the boxes
		// stay tight for the whole chunk. Straight from the bridge's arrays, as the chunk's.
		FRDGBufferRef Records = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), uint32(Splats)), TEXT("VGS.ClusterRecords"));
		GraphBuilder.QueueBufferUpload(Records, C.cluster_records, Splats * sizeof(uint32), [Keep = ChunkRef](const void*) {});
		FRDGBufferRef Ranges = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(2 * sizeof(uint32), uint32(C.clusters)), TEXT("VGS.ClusterRanges"));
		GraphBuilder.QueueBufferUpload(Ranges, C.cluster_ranges, C.clusters * 2 * sizeof(uint32), [Keep = ChunkRef](const void*) {});
		ChunkBuffers.ClusterRecords = GraphBuilder.ConvertToExternalBuffer(Records);
		ChunkBuffers.ClusterRanges = GraphBuilder.ConvertToExternalBuffer(Ranges);
		ChunkBuffers.NumClusters = uint32(C.clusters);
		ChunkBuffers.bClusterRecords = true;
		return;
	}

	// A capture written before clusters: runs of records in their stored order, which the
	// encoder has long kept spatially sorted, so the runs are compact enough to cull.
	const uint32 Clusters = uint32(FMath::DivideAndRoundUp<uint64>(FMath::Max<uint64>(Splats, 1), vgsunreal::RecordsPerCluster));
	TArray<uint32> RangeWords;
	RangeWords.SetNumUninitialized(int32(Clusters) * 2);
	for (uint32 K = 0; K < Clusters; ++K)
	{
		const uint64 First = uint64(K) * vgsunreal::RecordsPerCluster;
		RangeWords[K * 2] = uint32(First);
		RangeWords[K * 2 + 1] = uint32(FMath::Min<uint64>(vgsunreal::RecordsPerCluster, Splats - FMath::Min(Splats, First)));
	}
	FRDGBufferRef Ranges = CreateStructuredBuffer(GraphBuilder, TEXT("VGS.ClusterRanges"), 2 * sizeof(uint32), Clusters,
		RangeWords.GetData(), uint32(RangeWords.Num()) * sizeof(uint32));
	FRDGBufferRef Records = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), 1), TEXT("VGS.ClusterRecords.Unused"));
	AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(Records), 0u);
	ChunkBuffers.ClusterRecords = GraphBuilder.ConvertToExternalBuffer(Records);
	ChunkBuffers.ClusterRanges = GraphBuilder.ConvertToExternalBuffer(Ranges);
	ChunkBuffers.NumClusters = Clusters;
	ChunkBuffers.bClusterRecords = false;
}

void FVGSSplatSource::Evaluate_RenderThread(FRDGBuilder& GraphBuilder, const FVGSGpuFrameRef& Frame)
{
	SCOPE_CYCLE_COUNTER(STAT_VGS_Evaluate);
	const vgsb_packed_chunk& C = Frame->Chunk->Get();
	const uint32 NumSplats = uint32(C.splats);
	if (NumSplats == 0)
	{
		SplatBuffer = nullptr;
		UploadedSplats = 0;
		return;
	}
	if (ChunkBuffers.Serial != C.serial)
	{
		Proxy.bSplatMotionHistoryValid = false;
		UploadChunk_RenderThread(GraphBuilder, Frame->Chunk);
	}

	const int32 Degree = FMath::Max(vgsunreal::shDegree(C.sh_coefficients), 0);
	const int32 Coefficients = Degree > 0 ? C.sh_coefficients : 0;
	const uint32 Stride = vgsunreal::floatStride(Coefficients);

	// The records, written where they are drawn from: reused from frame to frame while
	// chunks fit, and sized in whole mebibytes as the uploads are.
	const uint64 Bytes = uint64(NumSplats) * Stride;
	if (SplatBuffer == Proxy.PreviousGpuBuffer)
	{
		Swap(SplatBuffer, SpareSplatBuffer);
	}
	if (!SplatBuffer.IsValid() || SplatBuffer->GetSize() < Bytes)
	{
		const uint32 Capacity = uint32(Align(Bytes, uint64(BufferGranularity)));
		SplatBuffer = GraphBuilder.ConvertToExternalBuffer(
			GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateByteAddressDesc(Capacity), TEXT("VGS.Splats")));
	}
	FRDGBufferRef Output = GraphBuilder.RegisterExternalBuffer(SplatBuffer);
	GraphBuilder.UseInternalAccessMode(Output); // left readable for the shadows by an earlier Prepare of this graph
	FRDGBufferRef Basis = CreateStructuredBuffer(GraphBuilder, TEXT("VGS.Basis"), sizeof(FVector4f), uint32(FMath::Max(Frame->Basis.Num(), 1)),
		Frame->Basis.GetData(), uint32(Frame->Basis.Num()) * sizeof(FVector4f));

	const auto Srv = [&GraphBuilder](const TRefCountPtr<FRDGPooledBuffer>& Buffer)
	{
		return GraphBuilder.CreateSRV(GraphBuilder.RegisterExternalBuffer(Buffer));
	};
	// Each record's normal, when the capture has them: one word per record, beside the records.
	const auto NormalUav = [this, &GraphBuilder, NumSplats]()
	{
		if (ChunkBuffers.bHasNormals)
		{
			const uint64 NormalBytes = uint64(NumSplats) * sizeof(uint32);
			if (!NormalBuffer.IsValid() || NormalBuffer->GetSize() < NormalBytes)
			{
				const uint32 Capacity = uint32(Align(NormalBytes, uint64(BufferGranularity)));
				NormalBuffer = GraphBuilder.ConvertToExternalBuffer(
					GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), Capacity / sizeof(uint32)), TEXT("VGS.SplatNormals")));
			}
			FRDGBufferRef Normals = GraphBuilder.RegisterExternalBuffer(NormalBuffer);
			GraphBuilder.UseInternalAccessMode(Normals);
			return GraphBuilder.CreateUAV(Normals);
		}
		NormalBuffer = nullptr;
		return GraphBuilder.CreateUAV(GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateStructuredDesc(sizeof(uint32), 1), TEXT("VGS.SplatNormals.Dummy")));
	};
	if (ChunkBuffers.bLossy)
	{
		FVGSTracksEvaluateCS::FParameters* T = GraphBuilder.AllocParameters<FVGSTracksEvaluateCS::FParameters>();
		T->Tracks = Srv(ChunkBuffers.Tracks);
		T->TrackCoefs = Srv(ChunkBuffers.TrackCoefs);
		T->Books = Srv(ChunkBuffers.Books);
		T->Basis = GraphBuilder.CreateSRV(Basis);
		T->Splats = NumSplats;
		T->Bones = uint32(C.bones);
		T->Frame = Frame->Frame;
		T->ShCoefficients = uint32(Coefficients);
		T->SplinesA = FIntVector4(C.track_splines[0], C.track_splines[1], C.track_splines[2], C.track_splines[3]);
		T->SplinesB = FIntVector4(C.track_splines[4], C.track_splines[5], 0, 0);
		T->Alpha = Frame->Alpha;
		T->Gain = Frame->Gain;
		T->DcOffset = Frame->DcOffset;
		T->Thinned = Frame->bThinned ? 1u : 0u;
		T->DensityThreshold = Frame->DensityThreshold;
		T->DensityExponent = Frame->DensityExponent;
		T->SplatStride = Stride;
		T->RWSplatBuffer = GraphBuilder.CreateUAV(Output);
		T->HasNormals = ChunkBuffers.bHasNormals ? 1u : 0u;
		T->RWNormalBuffer = NormalUav();
		T->ClusterRecords = Srv(ChunkBuffers.ClusterRecords);
		T->HasClusterRecords = ChunkBuffers.bClusterRecords ? 1u : 0u;
		TShaderMapRef<FVGSTracksEvaluateCS> TracksShader(GetGlobalShaderMap(GMaxRHIFeatureLevel));
		FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("VGS.EvaluateTracks %u", NumSplats), TracksShader, T,
			FComputeShaderUtils::GetGroupCountWrapped(NumSplats, FVGSTracksEvaluateCS::ThreadGroupSize));
	}
	else
	{
		FVGSPackedEvaluateCS::FParameters* P = GraphBuilder.AllocParameters<FVGSPackedEvaluateCS::FParameters>();
		P->SplatA = Srv(ChunkBuffers.SplatA);
		P->SplatB = Srv(ChunkBuffers.SplatB);
		P->SplatC = Srv(ChunkBuffers.SplatC);
		P->ShStatic = Srv(ChunkBuffers.ShStatic);
		P->ShTemporal = Srv(ChunkBuffers.ShTemporal);
		P->PositionTerms = Srv(ChunkBuffers.PositionTerms);
		P->RotationTerms = Srv(ChunkBuffers.RotationTerms);
		P->PositionSamples = Srv(ChunkBuffers.PositionSamples);
		P->RotationSamples = Srv(ChunkBuffers.RotationSamples);
		P->Books = Srv(ChunkBuffers.Books);
		P->Luts = Srv(ChunkBuffers.Luts);
		P->Basis = GraphBuilder.CreateSRV(Basis);
		P->Splats = NumSplats;
		P->Samples = uint32(C.samples);
		P->Frame = Frame->Frame;
		P->GroupCount = uint32(C.group_count);
		P->ShPlanes = uint32(C.sh_planes);
		P->ShCoefficients = uint32(Coefficients);
		P->EntriesStatic = uint32(C.entries_static);
		P->EntriesTemporal = uint32(C.entries_temporal);
		P->Sh0Stride = uint32(C.sh0_stride);
		P->OpacityStride = uint32(C.opacity_stride);
		P->BooksTemporal = uint32(C.sh_planes) * 3u * uint32(C.entries_static);
		P->BasisOffset = FIntVector4(C.basis_offset[0], C.basis_offset[1], C.basis_offset[2], C.basis_offset[3]);
		P->Alpha = Frame->Alpha;
		P->Normalized = Frame->Normalized;
		for (int32 G = 0; G < 8; ++G)
		{
			P->GroupA[G] = FVector4f(C.group_a[G * 4], C.group_a[G * 4 + 1], C.group_a[G * 4 + 2], C.group_a[G * 4 + 3]);
			P->GroupB[G] = FVector4f(C.group_b[G * 4], C.group_b[G * 4 + 1], C.group_b[G * 4 + 2], C.group_b[G * 4 + 3]);
		}
		P->Gain = Frame->Gain;
		P->DcOffset = Frame->DcOffset;
		P->Thinned = Frame->bThinned ? 1u : 0u;
		P->DensityThreshold = Frame->DensityThreshold;
		P->DensityExponent = Frame->DensityExponent;
		P->SplatStride = Stride;
		P->RWSplatBuffer = GraphBuilder.CreateUAV(Output);

		P->Normals = Srv(ChunkBuffers.Normals);
		P->HasNormals = ChunkBuffers.bHasNormals ? 1u : 0u;
		P->RWNormalBuffer = NormalUav();
		P->ClusterRecords = Srv(ChunkBuffers.ClusterRecords);
		P->HasClusterRecords = ChunkBuffers.bClusterRecords ? 1u : 0u;

		TShaderMapRef<FVGSPackedEvaluateCS> Shader(GetGlobalShaderMap(GMaxRHIFeatureLevel));
		FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("VGS.EvaluatePacked %u", NumSplats), Shader, P,
			FComputeShaderUtils::GetGroupCountWrapped(NumSplats, FVGSPackedEvaluateCS::ThreadGroupSize));
	}

	// The renderer's clusters at this instant: each cluster's box around its live splats.
	const uint32 Clusters = ChunkBuffers.NumClusters;
	const uint64 ClusterBytes = uint64(FMath::Max(Clusters, 1u)) * sizeof(FVGSSplatCluster);
	if (!ClusterBuffer.IsValid() || ClusterBuffer->GetSize() < ClusterBytes)
	{
		ClusterBuffer = GraphBuilder.ConvertToExternalBuffer(GraphBuilder.CreateBuffer(
			FRDGBufferDesc::CreateStructuredDesc(sizeof(FVGSSplatCluster), uint32(FMath::DivideAndRoundUp<uint64>(ClusterBytes, sizeof(FVGSSplatCluster)) * 5 / 4 + 1)),
			TEXT("VGS.Clusters")));
	}
	FRDGBufferRef ClusterOutput = GraphBuilder.RegisterExternalBuffer(ClusterBuffer);
	FVGSClusterBoundsCS::FParameters* B = GraphBuilder.AllocParameters<FVGSClusterBoundsCS::FParameters>();
	B->ClusterRanges = Srv(ChunkBuffers.ClusterRanges);
	B->Splats = GraphBuilder.CreateSRV(Output);
	B->SplatStride = Stride;
	B->Clusters = Clusters;
	B->BoundsScale = vgsunreal::SplatBoundsScale;
	B->RWClusters = GraphBuilder.CreateUAV(ClusterOutput);
	TShaderMapRef<FVGSClusterBoundsCS> BoundsShader(GetGlobalShaderMap(GMaxRHIFeatureLevel));
	FComputeShaderUtils::AddPass(GraphBuilder, RDG_EVENT_NAME("VGS.ClusterBounds %u", Clusters), BoundsShader, B,
		FComputeShaderUtils::GetGroupCountWrapped(int32(Clusters)));
	NumClusters = Clusters;
	ClusterBoxBuffer = nullptr; // float records: the shadow passes need no boxes

	UploadedSplats = NumSplats;
	SetLayout(NumSplats, Degree, Stride, false, nullptr);
}

void FVGSSplatSource::Upload_RenderThread(FRDGBuilder& GraphBuilder, const FVGSPackedFrameRef& Frame)
{
	// CPU frames are compacted independently and carry no stable record IDs.
	Proxy.bSplatMotionHistoryValid = false;
	SCOPE_CYCLE_COUNTER(STAT_VGS_Upload);
	SET_MEMORY_STAT(STAT_VGS_UploadBytes, Frame->Bytes.Num());
	if (Frame->NumSplats == 0 || Frame->Bytes.Num() == 0)
	{
		SplatBuffer = nullptr;
		NormalBuffer = nullptr;
		UploadedSplats = 0;
		ChunkBuffers = FChunkBuffers();
		return;
	}

	const uint32 Bytes = uint32(Frame->Bytes.Num());
	const uint32 Capacity = Align(Bytes, BufferGranularity);
	FRDGBufferRef Buffer = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateByteAddressDesc(Capacity), TEXT("VGS.Splats"));

	// The frame stays alive until RDG has copied it: the callback holds a reference.
	GraphBuilder.QueueBufferUpload(Buffer, Frame->Bytes.GetData(), Bytes, [Keep = Frame](const void*) {});

	// Kept beyond this graph, for the views and frames that show the same instant. The
	// renderer registers it again in the same graph, which RDG resolves to this buffer.
	SplatBuffer = GraphBuilder.ConvertToExternalBuffer(Buffer);
	UploadedSplats = Frame->NumSplats;

	// Its clusters, cut on the game thread (PackAndSend); the boxes again for the shadow
	// passes when the records are quantized, whose positions are relative to them.
	const int32 Clusters = int32(Frame->Clusters.size());
	if (!ensure(Clusters > 0))
	{
		SplatBuffer = nullptr;
		UploadedSplats = 0;
		return;
	}
	ClusterBuffer = GraphBuilder.ConvertToExternalBuffer(CreateStructuredBuffer(GraphBuilder, TEXT("VGS.Clusters"),
		sizeof(vgsunreal::ClusterRecord), uint32(Clusters), Frame->Clusters.data(), uint32(Clusters) * sizeof(vgsunreal::ClusterRecord)));
	NumClusters = uint32(Clusters);
	ClusterBoxBuffer = nullptr;
	if (Frame->bQuantized)
	{
		const std::vector<uint32_t> Boxes = vgsunreal::clusterBoxes(Frame->Clusters.data(), Frame->Clusters.size());
		FRDGBufferRef BoxBuffer = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(4 * sizeof(uint32), uint32(Clusters) * 2), TEXT("VGS.ClusterBoxes"));
		GraphBuilder.QueueBufferUpload(BoxBuffer, Boxes.data(), Boxes.size() * sizeof(uint32)); // copied
		ClusterBoxBuffer = GraphBuilder.ConvertToExternalBuffer(BoxBuffer);
	}
	// A CPU frame after packed ones: the chunk on the GPU is of no more use. Evaluated on
	// the CPU, a capture is lit by its splats' shortest axes; its normals are not uploaded.
	ChunkBuffers = FChunkBuffers();
	NormalBuffer = nullptr;
	SetLayout(Frame->NumSplats, Frame->SHDegree, Frame->Stride, Frame->bQuantized, &Frame->Quantization);
}

FVGSSplatSource::~FVGSSplatSource()
{
	if (ShadowVertexFactory.IsValid())
	{
		ShadowVertexFactory->ReleaseResource();
	}
}

bool FVGSSplatSource::Advance_RenderThread(FRDGBuilder& GraphBuilder)
{
	if (HistoryFrame != GFrameNumberRenderThread)
	{
		const bool bLitMotion = State.bLit && State.SelfIllumination < 1.0f;
		Proxy.PreviousGpuBuffer = bLitMotion ? SplatBuffer : nullptr;
		if (!bLitMotion) SpareSplatBuffer.SafeRelease();
		Proxy.PreviousLocalToWorld = LastRenderedTransform;
		Proxy.bMotionHistoryValid = bLitMotion && SplatBuffer.IsValid() && HistoryFrame != MAX_uint64 && HistoryFrame + 1 == GFrameNumberRenderThread;
		Proxy.bSplatMotionHistoryValid = ChunkBuffers.Serial != 0;
		HistoryFrame = GFrameNumberRenderThread;
		LastRenderedTransform = State.LocalToWorld;
		Proxy.bDeforming = true;
	}
	// Once per frame of the game, not per view family or view: the first uploads, the rest
	// reuse it.
	bool bAdvanced = false;
	if (PendingFrame.IsValid())
	{
		FVGSPackedFrameRef Frame = MoveTemp(PendingFrame);
		PendingFrame.Reset();
		Upload_RenderThread(GraphBuilder, Frame);
		bAdvanced = true;
	}
	if (PendingGpuFrame.IsValid())
	{
		FVGSGpuFrameRef Frame = MoveTemp(PendingGpuFrame);
		PendingGpuFrame.Reset();
		Evaluate_RenderThread(GraphBuilder, Frame);
		bAdvanced = true;
	}
	return bAdvanced;
}

void FVGSSplatSource::Prepare_RenderThread(FRDGBuilder& GraphBuilder)
{
	Advance_RenderThread(GraphBuilder);
	UpdateShadows_RenderThread(GraphBuilder);
}

void FVGSSplatSource::UpdateShadows_RenderThread(FRDGBuilder& GraphBuilder)
{
	if (!State.bVisible || !SplatBuffer.IsValid() || UploadedSplats == 0)
	{
		if (ShadowVertexFactory.IsValid())
		{
			ShadowVertexFactory->ClearSplats();
		}
		return;
	}

	// Shadow depth passes read the splats outside RDG, through the shadow vertex factory's
	// uniform buffer: RDG keeps them readable for the rest of the graph (the splat renderer
	// only reads them too) and leaves them so at its end, for the frames of the game where
	// the capture does not move on. The next upload or evaluation takes them back.
	GraphBuilder.UseExternalAccessMode(GraphBuilder.RegisterExternalBuffer(SplatBuffer), ERHIAccess::SRVMask);
	if (NormalBuffer.IsValid())
	{
		GraphBuilder.UseExternalAccessMode(GraphBuilder.RegisterExternalBuffer(NormalBuffer), ERHIAccess::SRVMask);
	}

	FRHICommandListBase& RHICmdList = GraphBuilder.RHICmdList;
	if (!ShadowVertexFactory.IsValid())
	{
		ShadowVertexFactory = MakeUnique<FVGSSplatShadowVertexFactory>(GMaxRHIFeatureLevel);
		ShadowVertexFactory->InitResource(RHICmdList);
	}

	FVGSSplatShadowParameters Parameters;
	FMemory::Memzero(Parameters);
	Parameters.Splats = SplatBuffer->GetSRV(RHICmdList, FRHIBufferSRVCreateInfo());
	Parameters.FileToComponent = State.CaptureToComponent;
	Parameters.NumSplats = UploadedSplats;
	Parameters.Stride = Proxy.GpuDataStride;
	Parameters.BufferFormat = Proxy.BufferFormat;
	// Quantized records' positions are relative to their clusters' boxes (VGSSplatClusterBoxes.ush).
	if (!ClusterBoxBuffer.IsValid())
	{
		if (!ShadowDummyBoxes.IsValid())
		{
			FRDGBufferRef Dummy = GraphBuilder.CreateBuffer(FRDGBufferDesc::CreateBufferDesc(4 * sizeof(uint32), 2), TEXT("VGS.ClusterBoxes.Dummy"));
			AddClearUAVPass(GraphBuilder, GraphBuilder.CreateUAV(Dummy, PF_R32G32B32A32_UINT), 0u);
			ShadowDummyBoxes = GraphBuilder.ConvertToExternalBuffer(Dummy);
		}
		GraphBuilder.UseExternalAccessMode(GraphBuilder.RegisterExternalBuffer(ShadowDummyBoxes), ERHIAccess::SRVMask);
	}
	else
	{
		GraphBuilder.UseExternalAccessMode(GraphBuilder.RegisterExternalBuffer(ClusterBoxBuffer), ERHIAccess::SRVMask);
	}
	const TRefCountPtr<FRDGPooledBuffer>& Boxes = ClusterBoxBuffer.IsValid() ? ClusterBoxBuffer : ShadowDummyBoxes;
	Parameters.ClusterBoxes = Boxes->GetSRV(RHICmdList, FRHIBufferSRVCreateInfo(PF_R32G32B32A32_UINT));
	Parameters.NumClusters = ClusterBoxBuffer.IsValid() ? NumClusters : 0u;
	Parameters.ScaleScale = Proxy.ScaleScale;
	Parameters.ScaleBias = Proxy.ScaleBias;
	Parameters.OpacityQuantization = FVector2f(Proxy.ColorScale.W, Proxy.ColorBias.W);
	Parameters.PointScale = State.PointScaleFactor;
	Parameters.OpacityScale = State.OpacityScale;
	if (NormalBuffer.IsValid())
	{
		// The editor's normals, written with their outward side.
		Parameters.Normals = NormalBuffer->GetSRV(RHICmdList, FRHIBufferSRVCreateInfo());
		Parameters.HasNormals = 1u;
	}
	Parameters.Center = State.LocalBounds.IsValid ? State.LocalBounds.GetCenter() : FVector3f::ZeroVector;
	Parameters.Inset = FMath::Max(State.ShadowInset, 0.0f);
	ShadowVertexFactory->SetParameters(RHICmdList, Parameters);
}

void FVGSSplatSource::AddShadowMeshes_RenderThread(const FPrimitiveSceneProxy& SceneProxy, const FSceneView& View, int32 ViewIndex, FMeshElementCollector& Collector, bool bReverseCulling) const
{
	if (ShadowVertexFactory.IsValid())
	{
		ShadowVertexFactory->AddShadowMeshes(SceneProxy, View, ViewIndex, Collector, bReverseCulling);
	}
}

void FVGSSplatSource::Collect_RenderThread(FRDGBuilder& GraphBuilder, const FSceneView& View, TArray<const FVGSSplatRenderProxy*>& OutProxies)
{
	// Normally done in Prepare, before the view family; a view the renderer drew without
	// preparing still shows the latest instant, and the shadows of the next frame cast it.
	if (Advance_RenderThread(GraphBuilder))
	{
		UpdateShadows_RenderThread(GraphBuilder);
	}

	if (!State.bVisible || !SplatBuffer.IsValid() || UploadedSplats == 0 || !ClusterBuffer.IsValid() || NumClusters == 0)
	{
		return;
	}

	// The capture keeps its own axes; the turn into Unreal's is in LocalToWorld, so the
	// harmonics are evaluated in the space they were fitted in (VGSSplatLayout.h).
	Proxy.SHCoordinateSpace = EVGSSplatCoordinateSpace::LH_FRU;
	Proxy.GpuBuffer = SplatBuffer;
	Proxy.ClusterBuffer = ClusterBuffer;
	Proxy.NumClusters = ClusterBuffer.IsValid() ? NumClusters : 0u;
	Proxy.ClusterBoxBuffer = ClusterBoxBuffer;
	Proxy.LocalToWorld = State.LocalToWorld;
	Proxy.WorldToLocal = State.WorldToLocal;
	Proxy.LocalBounds = State.LocalBounds;
	Proxy.PointScaleFactor = State.PointScaleFactor;
	Proxy.OpacityScale = State.OpacityScale;
	Proxy.InverseToneCurveStrength = State.InverseToneCurveStrength;
	Proxy.bInvertExpandGamutLUT = State.bInvertExpandGamut;
	Proxy.Intensity = State.Intensity;
	Proxy.bBlendInSRGB = State.bBlendInSRGB;
	Proxy.Grade = State.Grade;
	Proxy.Tint = State.Tint;
	Proxy.bLit = State.bLit;
	Proxy.SelfIllumination = State.SelfIllumination;
	Proxy.bAntialiased = State.bAntialiased;
	Proxy.Roughness = State.Roughness;
	Proxy.Specular = State.Specular;
	Proxy.NormalSmoothing = State.NormalSmoothing;
	Proxy.NormalBuffer = NormalBuffer;
	Proxy.bCastShadow = State.bCastShadow;
	Proxy.ShadowInset = State.ShadowInset;
	Proxy.bVisible = true;
	OutProxies.Add(&Proxy);
}
