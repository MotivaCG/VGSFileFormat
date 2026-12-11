// VGS: not Epic's. One splat renderer for the VGS and PGS plugins together.
//
// Each plugin has its own copy of the renderer (PGS's is this one renamed by
// tools/assemble_pgs.cmake), and each copy sorts only what it draws. With both plugins in a
// project, a capture of one and a scene of the other would be drawn one over the other,
// whatever their depth. So each renderer offers what it would draw through this modular
// feature, and the leader draws everything in one sort (tile rendering), the others none of
// their unlit proxies. The leader is the renderer with the last name of those built alike:
// VGS when both are there, so its console variables (r.VGSSplat.*) are the ones that apply.
//
// The interface is named without "VGSSplat" so that the renaming leaves it the same in both
// copies. Both renderers come from the same code, so their proxies are the same struct under
// two names; the leader reads the other's as its own only when ABI and proxy size match.
// Bump SPLAT_RENDERER_SHARE_ABI with any change to the proxy, the render item, or how the
// shaders read the splat or cluster buffers.

#pragma once

#include "CoreMinimal.h"
#include "Features/IModularFeature.h"
#include "Features/IModularFeatures.h"

class FRDGBuilder;
class FSceneView;
class FRHITexture;

#define SPLAT_RENDERER_SHARE_ABI 1

class ISplatRendererShare : public IModularFeature
{
public:
	static FName GetModularFeatureName()
	{
		static const FName Name(TEXT("SplatRendererShare"));
		return Name;
	}

	virtual ~ISplatRendererShare() = default;

	/** The plugin, "PGS" or "VGS". */
	virtual const TCHAR* GetRendererName() const = 0;
	/** SPLAT_RENDERER_SHARE_ABI as it was built. */
	virtual uint32 GetAbi() const = 0;
	/** sizeof its proxy. */
	virtual uint32 GetProxySize() const = 0;

	/** Render thread: true if this renderer draws View's scene this frame (it is on, and has a pass there). */
	virtual bool DrawsFor(const FSceneView& View) const = 0;

	/**
	 * Render thread, from the leader's post-process pass: the proxies this renderer's sources
	 * show in View and that it would draw there (not lit), each with its inverse tone curve
	 * LUT or null. The proxies are its own type; they stay valid while the pass is set up.
	 */
	virtual void CollectForLeader(FRDGBuilder& GraphBuilder, const FSceneView& View, TArray<TPair<const void*, FRHITexture*>>& OutItems) = 0;

	/** True if Self is built as Other is, so either can draw the other's proxies. */
	static bool AreCompatible(const ISplatRendererShare& Self, const ISplatRendererShare& Other)
	{
		return Self.GetAbi() == Other.GetAbi() && Self.GetProxySize() == Other.GetProxySize();
	}

	/**
	 * Render thread: the renderer that draws View for all of those compatible with Self that
	 * draw it, Self included: the last by name. Self, when no other is there.
	 */
	static ISplatRendererShare* FindLeader(ISplatRendererShare& Self, const FSceneView& View)
	{
		ISplatRendererShare* Leader = &Self;
		IModularFeatures::FScopedLockModularFeatureList Lock;
		for (ISplatRendererShare* Other : IModularFeatures::Get().GetModularFeatureImplementations<ISplatRendererShare>(GetModularFeatureName()))
		{
			if (Other != nullptr && Other != &Self && AreCompatible(Self, *Other) && Other->DrawsFor(View)
				&& FCString::Strcmp(Other->GetRendererName(), Leader->GetRendererName()) > 0)
			{
				Leader = Other;
			}
		}
		return Leader;
	}

	/** Render thread: every other compatible renderer drawing View, for the leader to collect from. */
	static TArray<ISplatRendererShare*> FindOthers(ISplatRendererShare& Self, const FSceneView& View)
	{
		TArray<ISplatRendererShare*> Others;
		IModularFeatures::FScopedLockModularFeatureList Lock;
		for (ISplatRendererShare* Other : IModularFeatures::Get().GetModularFeatureImplementations<ISplatRendererShare>(GetModularFeatureName()))
		{
			if (Other != nullptr && Other != &Self && AreCompatible(Self, *Other) && Other->DrawsFor(View))
			{
				Others.Add(Other);
			}
		}
		return Others;
	}
};
