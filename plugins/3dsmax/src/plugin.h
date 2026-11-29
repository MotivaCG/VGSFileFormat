// Shared by the plugin's sources: the module handle, string resources and the class
// descriptors the DLL exports.
#pragma once

#include <max.h>
#include <iparamb2.h>

extern HINSTANCE hInstance;

/** A string from vgs.rc's table; valid until the next call with the same id. */
const TCHAR *GetString(int id);

ClassDesc2 *GetVGSCaptureDesc();
ClassDesc2 *GetVGSImportDesc();

namespace vgs {
constexpr Class_ID VGSCaptureClassID(0x5a1c7e43, 0x2b9f6d11);
constexpr Class_ID VGSImportClassID(0x71e3a0c5, 0x4d2b8f97);
} // namespace vgs
