// VGS: exercises the production normal-moment writer and hardware UNDER blending.
#include "CoreTypes.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "GlobalShader.h"
#include "Misc/AutomationTest.h"
#include "PixelShaderUtils.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHIGPUReadback.h"
#include "RHIStaticStates.h"

class FVGSSplatSurfaceMomentsTestPS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FVGSSplatSurfaceMomentsTestPS);
	SHADER_USE_PARAMETER_STRUCT(FVGSSplatSurfaceMomentsTestPS, FGlobalShader);
	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		SHADER_PARAMETER(uint32, TestLayer)
		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()
};
IMPLEMENT_GLOBAL_SHADER(FVGSSplatSurfaceMomentsTestPS,
	"/Plugin/VGS/Private/SplatRenderer/VGSSplatSurfaceMomentsTest.usf", "MainPS", SF_Pixel);

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVGSSplatSurfaceMomentsTest,
	VGSSPLAT_PLUGIN_NAME TEXT(".Lighting.SurfaceMomentVisibility"),
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVGSSplatSurfaceMomentsTest::RunTest(const FString&)
{
	TArray<FLinearColor> Values, Filter;
	ENQUEUE_RENDER_COMMAND(VGSSplatTestSurfaceMoments)([&Values, &Filter](FRHICommandListImmediate& RHICmdList)
	{
		FRDGBuilder Graph(RHICmdList);
		FRDGTextureRef Targets[3];
		for (int32 Index = 0; Index < 3; ++Index)
		{
			Targets[Index] = Graph.CreateTexture(FRDGTextureDesc::Create2D(FIntPoint(4), PF_FloatRGBA,
				FClearValueBinding(FLinearColor(0, 0, 0, 1)), TexCreate_RenderTargetable | TexCreate_ShaderResource),
				Index == 0 ? TEXT("VGS.Test.Color") : Index == 1 ? TEXT("VGS.Test.Moments") : TEXT("VGS.Test.NormalMotion"));
		}
		TShaderMapRef<FVGSSplatSurfaceMomentsTestPS> Shader(GetGlobalShaderMap(GMaxRHIFeatureLevel));
		// One faint front surface, then many low-confidence back surfaces. They must not
		// become more visible because their normals have less confidence.
		for (uint32 Layer = 0; Layer < 65; ++Layer)
		{
			auto* P = Graph.AllocParameters<FVGSSplatSurfaceMomentsTestPS::FParameters>();
			P->TestLayer = Layer;
			for (int32 Index = 0; Index < 3; ++Index)
				P->RenderTargets[Index] = FRenderTargetBinding(Targets[Index], Layer == 0 ? ERenderTargetLoadAction::EClear : ERenderTargetLoadAction::ELoad);
			FPixelShaderUtils::AddFullscreenPass(Graph, GetGlobalShaderMap(GMaxRHIFeatureLevel),
				RDG_EVENT_NAME("VGS.Test.SurfaceLayer"), Shader, P, FIntRect(0, 0, 4, 4),
				TStaticBlendState<
					CW_RGBA, BO_Add, BF_DestAlpha, BF_One, BO_Add, BF_Zero, BF_InverseSourceAlpha,
					CW_RGBA, BO_Add, BF_DestAlpha, BF_One, BO_Add, BF_Zero, BF_InverseSourceAlpha,
					CW_RGBA, BO_Add, BF_DestAlpha, BF_One, BO_Add, BF_Zero, BF_InverseSourceAlpha>::GetRHI());
		}
		FRHIGPUTextureReadback Color(TEXT("VGS.Test.ColorReadback"));
		FRHIGPUTextureReadback Moments(TEXT("VGS.Test.MomentsReadback"));
		FRHIGPUTextureReadback NormalMotion(TEXT("VGS.Test.NormalReadback"));
		FRHIGPUTextureReadback* Readbacks[] = {&Color, &Moments, &NormalMotion};
		for (int32 Index = 0; Index < 3; ++Index) AddEnqueueCopyPass(Graph, Readbacks[Index], Targets[Index]);
		Graph.Execute();
		RHICmdList.SubmitAndBlockUntilGPUIdle();
		RHICmdList.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		for (FRHIGPUTextureReadback* Readback : Readbacks)
		{
			if (!Readback->IsReady()) return;
			int32 Pitch = 0;
			const auto* Pixels = static_cast<const FFloat16Color*>(Readback->Lock(Pitch));
			Values.Add(Pixels[2 * Pitch + 2].GetFloats());
			Filter.Add(Pixels[2 * Pitch].GetFloats());
			Readback->Unlock();
		}
	});
	FlushRenderingCommands();
	if (!TestEqual(TEXT("Three GPU targets read back"), Values.Num(), 3)) return false;
	TestTrue(TEXT("Normal confidence reflects agreement relative to coverage"),
		Filter[0].R == 0 && FMath::IsNearlyEqual(Filter[0].G, 0.02f, 0.0001f) && Filter[0].B > 0.999f);
	TestTrue(TEXT("An unsupported centre accepts neighbours, a reliable fold rejects them"),
		Filter[1].R > 0.999f && Filter[1].G < 0.001f);
	TestTrue(TEXT("Depth and normal targets preserve color transmittance"),
		FMath::IsNearlyEqual(Values[0].A, Values[1].A, 0.0005f) && FMath::IsNearlyEqual(Values[0].A, Values[2].A, 0.0005f));
	TestTrue(TEXT("Back layers cannot reverse the front surface normal"), Values[2].R < -0.01f);
	TestTrue(TEXT("Back-facing normals contribute nothing even behind a faint front surface"), FMath::IsNearlyEqual(Values[2].R, -0.05f, 0.001f));
	const float Coverage = 1.0f - Values[0].A;
	TestTrue(TEXT("Expected depth uses visible coverage"), FMath::IsNearlyEqual(Values[1].R / Coverage, 1.0f, 0.005f));
	TestTrue(TEXT("Motion uses visible coverage"), FMath::IsNearlyEqual(Values[2].G / Coverage, 0.01f, 0.0002f)
		&& FMath::IsNearlyEqual(Values[2].B / Coverage, -0.02f, 0.0003f));
	return true;
}
#endif
