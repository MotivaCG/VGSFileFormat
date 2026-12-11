#include "PGSSplatSceneProxy.h"

#include "PGSSplatComponent.h"
#include "PGSSplatGpu.h"

#include "SceneInterface.h"
#include "SceneManagement.h"
#include "SceneView.h"

FPGSSplatSceneProxy::FPGSSplatSceneProxy(const UPGSSplatComponent* Component, TSharedPtr<FPGSSplatGpu, ESPMode::ThreadSafe> InGpu, const FPGSShadowSettings& InSettings)
	: FPrimitiveSceneProxy(Component)
	, Gpu(MoveTemp(InGpu))
	, Settings(InSettings)
	, VertexFactory(GetScene().GetFeatureLevel())
{
	bFileAxesMirrored = Settings.FileToComponent.Determinant() < 0.0f;
}

FPGSSplatSceneProxy::~FPGSSplatSceneProxy()
{
	VertexFactory.ReleaseResource();
}

SIZE_T FPGSSplatSceneProxy::GetTypeHash() const
{
	static size_t UniquePointer;
	return reinterpret_cast<size_t>(&UniquePointer);
}

void FPGSSplatSceneProxy::CreateRenderThreadResources(FRHICommandListBase& RHICmdList)
{
	VertexFactory.InitResource(RHICmdList);
	if (!Gpu.IsValid() || Gpu->IsEmpty())
	{
		return;
	}
	Gpu->Ensure_RenderThread(RHICmdList);
	if (!Gpu->SplatsSRV.IsValid())
	{
		return;
	}

	FPGSSplatShadowParameters Parameters;
	FMemory::Memzero(Parameters);
	Parameters.Splats = Gpu->SplatsSRV;
	Parameters.FileToComponent = Settings.FileToComponent;
	Parameters.NumSplats = Gpu->NumSplats;
	Parameters.Stride = Gpu->Stride;
	Parameters.BufferFormat = Gpu->bQuantized ? 1u : 0u;
	if (Gpu->bQuantized)
	{
		const vgsunreal::Quantization& Q = Gpu->Quantization; // positions: their clusters' boxes
		Parameters.ScaleScale = FVector3f(Q.scaleScale[0], Q.scaleScale[1], Q.scaleScale[2]);
		Parameters.ScaleBias = FVector3f(Q.scaleBias[0], Q.scaleBias[1], Q.scaleBias[2]);
		Parameters.OpacityQuantization = FVector2f(Q.colorScale[3], Q.colorBias[3]);
	}
	// Quantized positions are relative to their clusters' boxes (VGSSplatClusterBoxes.ush).
	Parameters.ClusterBoxes = Gpu->ClusterBoxesSRV;
	Parameters.NumClusters = Gpu->bQuantized ? Gpu->NumClusters : 0u;
	Parameters.PointScale = Settings.PointScale;
	Parameters.OpacityScale = Settings.OpacityScale;
	Parameters.Normals = Gpu->NormalsSRV;
	Parameters.HasNormals = Gpu->NormalsSRV.IsValid() ? (Gpu->bNormalsFaceCamera ? 2u : 1u) : 0u;
	Parameters.Center = Gpu->Bounds.IsValid ? FVector3f(Gpu->Bounds.GetCenter()) : FVector3f::ZeroVector;
	Parameters.Inset = FMath::Max(Settings.Inset, 0.0f);
	VertexFactory.SetParameters(RHICmdList, Parameters);
}

FPrimitiveViewRelevance FPGSSplatSceneProxy::GetViewRelevance(const FSceneView* View) const
{
	FPrimitiveViewRelevance Relevance;
	Relevance.bDrawRelevance = IsShown(View);
	Relevance.bShadowRelevance = IsShadowCast(View);
	Relevance.bDynamicRelevance = true;
	Relevance.bStaticRelevance = false;
	// Shadows only: the splat renderer draws the splats in the view.
	Relevance.bRenderInMainPass = false;
	Relevance.bRenderInDepthPass = false;
	Relevance.bOpaque = true;
	return Relevance;
}

void FPGSSplatSceneProxy::GetDynamicMeshElements(const TArray<const FSceneView*>& Views, const FSceneViewFamily& ViewFamily, uint32 VisibilityMap, FMeshElementCollector& Collector) const
{
	if (!VertexFactory.HasParameters())
	{
		return;
	}
	const bool bReverseCulling = bFileAxesMirrored != IsLocalToWorldDeterminantNegative();
	for (int32 ViewIndex = 0; ViewIndex < Views.Num(); ++ViewIndex)
	{
		if (VisibilityMap & (1u << ViewIndex))
		{
			VertexFactory.AddShadowMeshes(*this, *Views[ViewIndex], ViewIndex, Collector, bReverseCulling);
		}
	}
}
