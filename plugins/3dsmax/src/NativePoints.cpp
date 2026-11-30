#include "NativePoints.h"

#include <iFnPub.h>
#include <iparamb2.h>
#include <max.h>
#include <plugapi.h>

#include <algorithm>

namespace vgs {

namespace {

constexpr Class_ID EditablePointClassID(0x446648d7, 0x53c70ee2);

/** The PointObject interface's descriptor, found once by name on Editable_Point's class. */
FPInterfaceDesc *pointObjectDesc() {
  static FPInterfaceDesc *desc = [] () -> FPInterfaceDesc * {
    ClassEntry *entry =
        GetCOREInterface()->GetDllDir().ClassDir().FindClassEntry(GEOMOBJECT_CLASS_ID, EditablePointClassID);
    ClassDesc *cd = entry ? entry->FullCD() : nullptr;
    if (!cd)
      return nullptr;
    FPInterface *found = cd->GetInterface(_M("PointObject"));
    return found ? static_cast<FPInterfaceDesc *>(found) : nullptr;
  }();
  return desc;
}

/** One PointObject call: its function, declared parameter types and enumerations. */
class Call {
public:
  Call(FPInterface *fp, FPInterfaceDesc *desc, const MCHAR *name) : fp_(fp), desc_(desc) {
    id_ = desc->FindFn(name);
    def_ = id_ == FP_NO_FUNCTION ? nullptr : desc->GetFnDef(id_);
    name_ = name;
  }
  bool ok() const { return def_ != nullptr; }
  int paramCount() const { return def_ ? int(def_->params.Count()) : 0; }
  ParamType2 type(int i) const { return def_->params[i]->type; }

  /** The integer code of enum value `symbol` for parameter `i`. */
  int enumCode(int i, const MCHAR *symbol) const {
    const EnumID enumId = def_->params[i]->enumID;
    for (int e = 0; e < desc_->enumerations.Count(); ++e) {
      FPEnum *table = desc_->enumerations[e];
      if (table->ID != enumId)
        continue;
      for (int k = 0; k < table->enumeration.Count(); ++k)
        if (_tcsicmp(table->enumeration[k].name, symbol) == 0)
          return table->enumeration[k].code;
    }
    return -1;
  }

  bool invoke(FPParams &params, FPValue &result, std::string &error) const {
    const FPStatus status = fp_->Invoke(id_, result, &params);
    if (status != FPS_OK) {
      error = "PointObject call failed: " + std::string(name_.ToUTF8().data());
      return false;
    }
    if (result.type == TYPE_bool && !result.b) {
      error = "PointObject call returned false: " + std::string(name_.ToUTF8().data());
      return false;
    }
    return true;
  }

private:
  FPInterface *fp_;
  FPInterfaceDesc *desc_;
  FunctionID id_ = FP_NO_FUNCTION;
  FPFunctionDef *def_ = nullptr;
  MSTR name_;
};

/** Sets the integer or boolean parameter `name` in whichever of `object`'s parameter
 * blocks declares it. Returns false if none does. */
bool setIntParam(Object *object, const MCHAR *name, int value) {
  for (int i = 0; i < object->NumParamBlocks(); ++i) {
    IParamBlock2 *block = object->GetParamBlock(i);
    if (!block)
      continue;
    const int index = block->GetDesc()->NameToIndex(name);
    if (index >= 0)
      return block->SetValue(block->IndextoID(index), 0, value) != FALSE;
  }
  return false;
}

/** Appends an empty parameter and returns it, so tables are filled in place, not copied. */
FPValue &addParam(FPParams &params) {
  // Room for every parameter up front: growing would copy the tables already filled.
  if (params.params.length() == 0)
    params.params.reserve(8);
  params.params.append(FPValue());
  return params.params[params.params.length() - 1];
}

} // namespace

bool nativePointsAvailable() { return pointObjectDesc() != nullptr; }

Object *buildNativePoints(const SplatFrame &frame, bool harmonics, const FilteredSplats *filtered,
                          const SplatGrade &grade, const Viewpoint *viewpoint,
                          std::string &error) {
  FPInterfaceDesc *desc = pointObjectDesc();
  if (!desc) {
    error = "3ds Max's Points system is missing (needs 2027.3 with Advanced Modeling)";
    return nullptr;
  }
  Object *object = static_cast<Object *>(
      GetCOREInterface()->CreateInstance(GEOMOBJECT_CLASS_ID, EditablePointClassID));
  if (!object) {
    error = "could not create an Editable_Point";
    return nullptr;
  }
  FPInterface *fp = static_cast<FPInterface *>(object->GetInterface(desc->GetID()));
  if (!fp) {
    object->MaybeAutoDelete();
    error = "Editable_Point has no PointObject interface";
    return nullptr;
  }
  auto fail = [&]() -> Object * {
    object->MaybeAutoDelete();
    return nullptr;
  };
  // The capture draws as splats only, without the Points object's floor icon.
  setIntParam(object, _M("displayIcon"), FALSE);

  const int n = int(frame.count);
  Call addPoints(fp, desc, _M("AddPoints"));
  Call addStandard(fp, desc, _M("AddStandardChannel"));
  Call addChannel(fp, desc, _M("AddChannel"));
  Call setValues(fp, desc, _M("SetChannelValues"));
  if (!addPoints.ok() || !addStandard.ok() || !addChannel.ok() || !setValues.ok() ||
      addPoints.paramCount() != 2 || setValues.paramCount() != 3) {
    error = "PointObject's functions are not the ones this plugin was written for";
    return fail();
  }

  // Positions, typed: the cheap part. Tables the call fills (by-reference parameters) are
  // ours: read, then detached from their FPValue before it is destroyed, so whatever
  // FPValue::Free does with by-reference pointers never touches them.
  std::vector<int> ids;
  {
    FPParams params;
    FPValue &positions = addParam(params);
    positions.InitTab(addPoints.type(0), n);
    for (int i = 0; i < n; ++i) {
      const float *p = &frame.positions[size_t(i) * 3];
      Point3 *&slot = (*positions.p_tab)[i];
      if (slot)
        *slot = Point3(p[0], p[1], p[2]);
      else
        slot = new Point3(p[0], p[1], p[2]);
    }
    auto *out = new Tab<int>();
    FPValue &idsOut = addParam(params);
    idsOut.type = addPoints.type(1);
    idsOut.i_tab = out;
    FPValue result;
    const bool done = addPoints.invoke(params, result, error);
    ids.assign(out->Addr(0), out->Addr(0) + out->Count());
    params.params[1].i_tab = nullptr;
    delete out;
    if (!done)
      return fail();
    if (int(ids.size()) != n) {
      error = "AddPoints returned " + std::to_string(ids.size()) + " ids for " + std::to_string(n);
      return fail();
    }
  }

  // SetChannelValues takes its values as FPValues - "value" in MAXScript's listing, but not
  // MAXScript Values - so each splat's value goes in typed, with no script objects made.
  const int valueBase = int(setValues.type(2)) & ~(TYPE_BY_REF | TYPE_BY_VAL | TYPE_BY_PTR | TYPE_TAB);
  if (valueBase != TYPE_FPVALUE) {
    error = "SetChannelValues takes its values as an unexpected type";
    return fail();
  }
  // A channel's values through SetChannelValues; `fill(value, i)` loads splat i's.
  auto setChannel = [&](int channel, auto &&fill) -> bool {
    FPParams params;
    addParam(params).Load(setValues.type(0), channel);
    FPValue &idValues = addParam(params);
    idValues.InitTab(setValues.type(1), n);
    for (int i = 0; i < n; ++i)
      (*idValues.i_tab)[i] = ids[size_t(i)];
    FPValue &values = addParam(params);
    values.InitTab(setValues.type(2), n);
    for (int i = 0; i < n; ++i) {
      FPValue *&slot = (*values.fpv_tab)[i];
      if (!slot)
        slot = new FPValue();
      fill(*slot, size_t(i));
    }
    FPValue result;
    return setValues.invoke(params, result, error);
  };
  auto standardChannel = [&](const MCHAR *symbol) -> int {
    const int code = addStandard.enumCode(0, symbol);
    if (code < 0)
      return -1;
    FPParams params;
    addParam(params).Load(addStandard.type(0), code);
    FPValue &out = addParam(params);
    out.type = addStandard.type(1);
    out.iptr = new int(-1);
    FPValue result;
    const bool done = addStandard.invoke(params, result, error);
    const int channel = *params.params[1].iptr;
    delete params.params[1].iptr;
    params.params[1].iptr = nullptr;
    return done ? channel : -1;
  };

  const int scale = standardChannel(_M("GSScale"));
  const int orient = standardChannel(_M("GSOrient"));
  const int opacity = standardChannel(_M("GSOpacity"));
  const int colour = standardChannel(_M("Color"));
  if (scale < 0 || orient < 0 || opacity < 0 || colour < 0)
    return fail();

  if (!setChannel(scale, [&](FPValue &v, size_t i) {
        const float *s = filtered ? &filtered->scales[i * 3] : &frame.scales[i * 3];
        Point3 value(s[0], s[1], s[2]);
        v.Load(TYPE_POINT3_BV, &value);
      }))
    return fail();
  if (!setChannel(orient, [&](FPValue &v, size_t i) {
        // Max's Quat is x y z w; these are the importer's values for the same rotation.
        const float *q = &frame.rotations[i * 4];
        Quat value(q[1], q[2], q[3], q[0]);
        v.Load(TYPE_QUAT_BV, &value);
      }))
    return fail();
  if (!setChannel(opacity, [&](FPValue &v, size_t i) {
        v.Load(TYPE_FLOAT, filtered ? filtered->opacities[i] : frame.radiance[i * 4 + 3]);
      }))
    return fail();
  // The colours, graded. Seen from a known viewpoint, the harmonics are evaluated for it and
  // not handed over; otherwise they go in as channels, turned to object axes and graded
  // around the base colour to first order.
  const bool viewed = viewpoint && harmonics && frame.shCoefficients > 0;
  const int k = harmonics && !viewed ? frame.shCoefficients : 0;
  const size_t count = frame.count;
  std::vector<Color> colours(count);
  std::vector<float> gradedSh;
  if (k > 0)
    gradedSh.resize(frame.sh.size());
  const ShRotation &turn = captureToObjectSh();
  for (size_t i = 0; i < count; ++i) {
    Color base;
    if (viewed) {
      const float *p = &frame.positions[i * 3];
      const Point3 direction = objectToCapture(viewpoint->directionTo(Point3(p[0], p[1], p[2])));
      splatColour(frame, i, direction, &base.r);
    } else {
      const float *r = &frame.radiance[i * 4];
      base = Color(0.5f + ShC0 * r[0], 0.5f + ShC0 * r[1], 0.5f + ShC0 * r[2]);
    }
    colours[i] = grade.apply(base);
    if (gradedSh.empty())
      continue;
    const ColourJacobian slope = grade.jacobian(base);
    for (int j = 0; j < k; ++j) {
      float turned[3] = {0, 0, 0};
      for (int m = 0; m < k; ++m) {
        const float weight = turn[j][m];
        if (weight == 0)
          continue;
        const float *in = &frame.sh[(size_t(m) * count + i) * 3];
        for (int c = 0; c < 3; ++c)
          turned[c] += weight * in[c];
      }
      float *out = &gradedSh[(size_t(j) * count + i) * 3];
      for (int c = 0; c < 3; ++c)
        out[c] = slope.m[c][0] * turned[0] + slope.m[c][1] * turned[1] +
                 slope.m[c][2] * turned[2];
    }
  }
  const std::vector<float> &sh = gradedSh;

  if (!setChannel(colour, [&](FPValue &v, size_t i) {
        const Color &c = colours[i];
        AColor value(std::max(0.0f, c.r), std::max(0.0f, c.g), std::max(0.0f, c.b), 1.0f);
        v.Load(TYPE_FRGBA_BV, &value);
      }))
    return fail();

  // Point normals, when the capture has them.
  if (!frame.normals.empty()) {
    const int normal = standardChannel(_M("InstanceNormal"));
    if (normal < 0)
      return fail();
    if (!setChannel(normal, [&](FPValue &v, size_t i) {
          const float *p = &frame.normals[i * 3];
          Point3 value(p[0], p[1], p[2]);
          v.Load(TYPE_POINT3_BV, &value);
        }))
      return fail();
  }

  // Harmonics: one F32 channel per coefficient and colour, in the PLY's planar order
  // (all of red's coefficients, then green's, then blue's), as the PLY importer leaves them.
  if (k > 0) {
    const int f32 = addChannel.enumCode(1, _M("F32"));
    for (int c = 0; c < 3; ++c)
      for (int j = 0; j < k; ++j) {
        MSTR name;
        name.printf(_M("Autodesk 3dsmax GS-f_rest_%d"), c * k + j);
        int channel = -1;
        {
          FPParams params;
          // The name is a string or an MSTR depending on how the interface declares it.
          FPValue &text = addParam(params);
          text.type = addChannel.type(0);
          const int base = int(text.type) & ~(TYPE_BY_REF | TYPE_BY_VAL | TYPE_BY_PTR);
          MSTR nameCopy = name;
          if (base == TYPE_STRING)
            text.s = name.data();
          else if (base == TYPE_TSTR)
            text.tstr = &nameCopy;
          else {
            error = "AddChannel takes its name as an unexpected type";
            return fail();
          }
          addParam(params).Load(TYPE_INT, f32);
          params.params[1].type = addChannel.type(1);
          // The default value: an FPValue of ours, detached below like the other pointers.
          FPValue *zero = new FPValue(TYPE_FLOAT, 0.0f);
          FPValue &fallback = addParam(params);
          fallback.type = addChannel.type(2);
          fallback.fpv = zero;
          FPValue &out = addParam(params);
          out.type = addChannel.type(3);
          out.iptr = new int(-1);
          FPValue result;
          const bool done = addChannel.invoke(params, result, error);
          channel = *params.params[3].iptr;
          delete params.params[3].iptr;
          params.params[3].iptr = nullptr;
          params.params[2].fpv = nullptr;
          delete zero;
          params.params[0].s = nullptr; // the name is ours (s and tstr share the union)
          if (!done || channel < 0)
            return fail();
        }
        if (!setChannel(channel, [&](FPValue &v, size_t i) {
              v.Load(TYPE_FLOAT, sh[(size_t(j) * count + i) * 3 + size_t(c)]);
            }))
          return fail();
      }
  }
  return object;
}

} // namespace vgs
