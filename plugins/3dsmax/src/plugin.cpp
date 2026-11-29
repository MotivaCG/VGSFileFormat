// The DLL's entry points: what 3ds Max asks a plugin module for when it loads it.
#include "plugin.h"
#include "InfoPanel.h"
#include "resource.h"

#include <map>

HINSTANCE hInstance = nullptr;

BOOL WINAPI DllMain(HINSTANCE module, ULONG reason, LPVOID) {
  if (reason == DLL_PROCESS_ATTACH) {
    hInstance = module;
    DisableThreadLibraryCalls(module);
  }
  return TRUE;
}

const TCHAR *GetString(int id) {
  // One buffer per id, so two strings fetched for one call do not overwrite each other.
  static std::map<int, TSTR> strings;
  TSTR &text = strings[id];
  if (text.isNull()) {
    TCHAR buffer[512] = {};
    if (hInstance && LoadString(hInstance, id, buffer, int(std::size(buffer))) > 0)
      text = buffer;
  }
  return text.data();
}

extern "C" {

const TCHAR *LibDescription() { return GetString(IDS_LIBDESCRIPTION); }

int LibNumberClasses() { return 2; }

ClassDesc *LibClassDesc(int i) {
  switch (i) {
  case 0:
    return GetVGSCaptureDesc();
  case 1:
    return GetVGSImportDesc();
  default:
    return nullptr;
  }
}

ULONG LibVersion() { return VERSION_3DSMAX; }

int LibInitialize() { return TRUE; }

int LibShutdown() {
  vgs::releaseLogo();
  return TRUE;
}

// The plugin holds players with threads of their own: load it when the scene needs it,
// not deferred behind a stub that cannot answer for its classes.
ULONG CanAutoDefer() { return FALSE; }
}
