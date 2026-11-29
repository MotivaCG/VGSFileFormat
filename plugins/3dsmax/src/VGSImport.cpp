// File > Import for .vgs and .pgs: one VGS Capture object per file, with the scene's frame
// rate and range fitted to it, as the Blender and Houdini imports do.
#include "VGSCapture.h"
#include "resource.h"

#include <impexp.h>

namespace vgs {

namespace {

class VGSImport : public SceneImport {
public:
  int ExtCount() override { return 2; }
  const MCHAR *Ext(int n) override { return n == 0 ? _M("vgs") : _M("pgs"); }
  const MCHAR *LongDesc() override { return GetString(IDS_IMPORT_LONG); }
  const MCHAR *ShortDesc() override { return GetString(IDS_IMPORT_SHORT); }
  const MCHAR *AuthorName() override { return _M("Victor M. Feliz"); }
  const MCHAR *CopyrightMessage() override { return _M("Copyright 2026 Victor M. Feliz"); }
  const MCHAR *OtherMessage1() override { return _M(""); }
  const MCHAR *OtherMessage2() override { return _M(""); }
  unsigned int Version() override { return 10; }
  void ShowAbout(HWND) override {}

  int DoImport(const MCHAR *name, ImpInterface *ii, Interface *ip, BOOL) override {
    auto *capture = static_cast<VGSCapture *>(
        ip->CreateInstance(GEOMOBJECT_CLASS_ID, VGSCaptureClassID));
    if (!capture || !capture->pblock)
      return IMPEXP_FAIL;
    capture->pblock->SetValue(pb_file, 0, name);

    ImpNode *node = ii->CreateNode();
    if (!node)
      return IMPEXP_FAIL;
    node->Reference(capture);
    MSTR path(name), file, folder;
    SplitPathFile(path, &folder, &file);
    MSTR base = file;
    const int dot = base.last(_M('.'));
    if (dot > 0)
      base.remove(dot);
    node->SetName(base.data());
    ii->AddNodeToScene(node);

    capture->fitScene();
    ii->RedrawViews();
    return IMPEXP_SUCCESS;
  }
};

class VGSImportClassDesc : public ClassDesc2 {
public:
  int IsPublic() override { return TRUE; }
  void *Create(BOOL) override { return new VGSImport(); }
  const TCHAR *ClassName() override { return GetString(IDS_IMPORT_CLASS); }
  const TCHAR *NonLocalizedClassName() override { return _T("VGS Capture Import"); }
  SClass_ID SuperClassID() override { return SCENE_IMPORT_CLASS_ID; }
  Class_ID ClassID() override { return VGSImportClassID; }
  const TCHAR *Category() override { return GetString(IDS_CATEGORY); }
  const TCHAR *InternalName() override { return _T("VGSCaptureImport"); }
  HINSTANCE HInstance() override { return hInstance; }
};

VGSImportClassDesc importDesc;

} // namespace

} // namespace vgs

ClassDesc2 *GetVGSImportDesc() { return &vgs::importDesc; }
