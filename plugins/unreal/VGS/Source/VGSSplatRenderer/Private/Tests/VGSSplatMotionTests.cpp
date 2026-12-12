// VGS: production motion-history selection, executed on the GPU at zero/nonzero thresholds.
#include "CoreTypes.h"
#if WITH_DEV_AUTOMATION_TESTS
#include "GlobalShader.h"
#include "Misc/AutomationTest.h"
#include "PixelShaderUtils.h"
#include "RenderGraphUtils.h"
#include "RenderingThread.h"
#include "RHIGPUReadback.h"

class FVGSSplatMotionTestPS : public FGlobalShader
{
public:
	DECLARE_GLOBAL_SHADER(FVGSSplatMotionTestPS);
	SHADER_USE_PARAMETER_STRUCT(FVGSSplatMotionTestPS, FGlobalShader);
	BEGIN_SHADER_PARAMETER_STRUCT(FParameters, )
		RENDER_TARGET_BINDING_SLOTS()
	END_SHADER_PARAMETER_STRUCT()
};
IMPLEMENT_GLOBAL_SHADER(FVGSSplatMotionTestPS,
	"/Plugin/VGS/Private/SplatRenderer/VGSSplatMotionTest.usf", "MainPS", SF_Pixel);

IMPLEMENT_SIMPLE_AUTOMATION_TEST(FVGSSplatMotionTest,
	VGSSPLAT_PLUGIN_NAME TEXT(".Lighting.MotionBirthVisibility"),
	EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)

bool FVGSSplatMotionTest::RunTest(const FString&)
{
	TArray<FLinearColor> Values;
	ENQUEUE_RENDER_COMMAND(VGSSplatTestMotionBirth)([&Values](FRHICommandListImmediate& RHICmdList)
	{
		FRDGBuilder Graph(RHICmdList);
		FRDGTextureRef Target = Graph.CreateTexture(FRDGTextureDesc::Create2D(FIntPoint(4, 1), PF_FloatRGBA,
			FClearValueBinding::Black, TexCreate_RenderTargetable | TexCreate_ShaderResource), TEXT("VGS.Test.MotionBirth"));
		auto* P = Graph.AllocParameters<FVGSSplatMotionTestPS::FParameters>();
		P->RenderTargets[0] = FRenderTargetBinding(Target, ERenderTargetLoadAction::EClear);
		TShaderMapRef<FVGSSplatMotionTestPS> Shader(GetGlobalShaderMap(GMaxRHIFeatureLevel));
		FPixelShaderUtils::AddFullscreenPass(Graph, GetGlobalShaderMap(GMaxRHIFeatureLevel),
			RDG_EVENT_NAME("VGS.Test.MotionBirth"), Shader, P, FIntRect(0, 0, 4, 1));
		FRHIGPUTextureReadback Readback(TEXT("VGS.Test.MotionBirthReadback"));
		AddEnqueueCopyPass(Graph, &Readback, Target);
		Graph.Execute();
		RHICmdList.SubmitAndBlockUntilGPUIdle();
		RHICmdList.ImmediateFlush(EImmediateFlushType::FlushRHIThread);
		if (!Readback.IsReady()) return;
		int32 Pitch = 0;
		const auto* Pixels = static_cast<const FFloat16Color*>(Readback.Lock(Pitch));
		for (int32 Case = 0; Case < 4; ++Case) Values.Add(Pixels[Case].GetFloats());
		Readback.Unlock();
	});
	FlushRenderingCommands();
	if (!TestEqual(TEXT("Four GPU history cases read back"), Values.Num(), 4)) return false;
	TestTrue(TEXT("A born splat at the default zero threshold keeps only actor motion"), Values[0].Equals(FLinearColor(2, 0, 0, 1), 0.001f));
	TestTrue(TEXT("A born splat at a positive threshold keeps only actor motion"), Values[1].Equals(FLinearColor(2, 0, 0, 1), 0.001f));
	TestTrue(TEXT("An existing splat keeps deformation as well as actor motion"), Values[2].Equals(FLinearColor(4, 3, 4, 1), 0.001f));
	TestTrue(TEXT("Opacity at a positive threshold is valid history"), Values[3].Equals(FLinearColor(4, 3, 4, 1), 0.001f));
	return true;
}
#endif
