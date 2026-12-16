// SPDX-License-Identifier: LicenseRef-VGS-Editor-Proprietary
// Copyright (c) 2026 Víctor M. Feliz. All rights reserved.
//
// Proprietary software owned by Víctor M. Feliz.
// ScanMeNow and The4DScanner are licensed for internal use only.
// No ownership, sale, redistribution, sublicensing or modification rights
// are granted. All other rights remain reserved to the copyright holder.
// See LICENSE.md for the limited use grant and applicable terms.
// Other uses require prior written authorisation, subject to mandatory law.

#include "viewport.h"
#include "splatselfshadow.h"
#include "pointvisibility.h"
#include <limits>
#include "viewcube.h"
#include "editortheme.h"
#include <QElapsedTimer>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QGuiApplication>
#include <QScreen>
#include <QWindow>
#include <QPainter>
#include <QPainterPathStroker>
#include <QLabel>
#include <QSurfaceFormat>
#include <QOpenGLFramebufferObject>
#include <QWheelEvent>
#include <QtMath>
#include <QQuaternion>
#include <algorithm>
#include <array>
#include <cstddef>
#include <numeric>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <cstring>

// The point and splat shaders share everything from colour (base + SH) to modifiers and the
// edit-time colour code; they differ in where a record comes from and what is drawn for it.
static const char *pointInputs = R"GLSL(
#version 330 core
layout(location=0) in vec3 position;
layout(location=1) in vec3 color;
layout(location=2) in float sourceId;
layout(location=3) in float modifierVisibility;
)GLSL";
static const char *recordShading = R"GLSL(
uniform bool usePurgeMask;
uniform mat4 model, view, projection;
uniform vec3 eyeLocal;
uniform samplerBuffer shData;
uniform int shCoefficients; // per record in shData
uniform int shEvaluated;    // how many of them to use: 0, 3, 8 or 15 for SH0..SH3
uniform bool blendSh;
uniform usamplerBuffer blendIndices;
uniform int blendEndCount;
uniform float blendFraction;
uniform mat3 colourMatrix;  // the Colour modifiers', on the colour as seen
out vec4 rgba;
// Splats an Erase modifier has picked, while its picks are edited: drawn hot pink.
vec3 marked(vec3 c) { return usePurgeMask && abs(modifierVisibility-0.75)<0.1 ? mix(c,vec3(1.0,0.2,0.75),0.7) : c; }
#ifdef VGS_LIGHTING
// The PGS editor's lights (Viewport::setLights): the colour as captured, in linear light, is
// lit by each enabled light along the record's normal, then mixed with it as captured by
// selfIllumination, as Unreal's lerp: 0 lit only, 1 as captured whatever the lights. With no
// light the colour stays as it is.
uniform int lightCount;
uniform vec4 lightPosition[8]; // xyz: a point light's position, or the way a directional one travels; w: 1 directional
uniform vec4 lightColour[8];   // rgb: colour times intensity; a: a point light's range, 0 for none
uniform float selfIllumination;
uniform samplerBuffer normalData; // xyz per record
uniform bool hasNormals;
uniform bool useSelfShadows;
uniform samplerBuffer selfShadowNodes;
uniform samplerBuffer selfShadowSplats;
uniform bool spatialOrder;
uniform int selfShadowNodeCount;
uniform mat4 shadowToCapture;
uniform mat4 shadowFromRecord;
uniform float shadowBias;
float shadowVisibility(vec3 normal,int light) {
    vec3 offset=mat3(shadowToCapture)*normal*shadowBias;
    vec3 origin=(shadowFromRecord*vec4(position,1)).xyz+offset;
    vec3 ray=lightPosition[light].w>0.5 ? mat3(shadowToCapture)*(-normalize(lightPosition[light].xyz))
        : (shadowToCapture*vec4(lightPosition[light].xyz,1)).xyz-origin;
    float rayLength=length(ray);if(rayLength<1e-8) return 1.0;ray/=rayLength;
    float end=lightPosition[light].w>0.5 ? 1e20 : rayLength;
    float bias=max(1e-6,length(offset)*0.25),visibility=1.0;int node=0;
    // Preorder escape links avoid a per-invocation stack, including at a missed subtree.
    while(node<selfShadowNodeCount && visibility>0.02) {
        vec4 lo=texelFetch(selfShadowNodes,node*2),hi=texelFetch(selfShadowNodes,node*2+1);
        float begin=0.0,finish=end;bool hit=all(greaterThanEqual(hi.xyz,lo.xyz));
        for(int axis=0;axis<3;++axis) {
            if(abs(ray[axis])<1e-12) {if(origin[axis]<lo[axis] || origin[axis]>hi[axis]) hit=false;}
            else {float a=(lo[axis]-origin[axis])/ray[axis],b=(hi[axis]-origin[axis])/ray[axis];begin=max(begin,min(a,b));finish=min(finish,max(a,b));}
        }
        hit=hit && finish>=begin;
        if(lo.w>0.0) {node=hit ? node+1 : int(lo.w);continue;}
        ++node;
        if(!hit) continue;
        int first=int(hi.w),count=-int(lo.w);
        for(int i=0;i<count && visibility>0.02;++i) {
            int base=(first+i)*4;vec4 centre=texelFetch(selfShadowSplats,base);
            if(centre.w<2.0/255.0) continue;
            vec4 r0=texelFetch(selfShadowSplats,base+1);if(r0.w==sourceId) continue;
            vec3 r1=texelFetch(selfShadowSplats,base+2).xyz,r2=texelFetch(selfShadowSplats,base+3).xyz;
            vec3 relative=origin-centre.xyz,o=vec3(dot(r0.xyz,relative),dot(r1,relative),dot(r2,relative));
            vec3 v=vec3(dot(r0.xyz,ray),dot(r1,ray),dot(r2,ray));float length2=dot(v,v);if(length2<1e-20) continue;
            float t=-dot(o,v)/length2;if(t<=bias || t>=end) continue;
            vec3 p=o+v*t;float distance=dot(p,p);if(distance>12.25) continue;
            float alpha=centre.w*exp(-0.5*distance);
            if(alpha>=2.0/255.0) visibility*=1.0-min(alpha,0.995)*smoothstep(bias,2.0*bias,t);
        }
    }
    return visibility;
}
vec3 toLinear(vec3 c) { return mix(c/12.92,pow((c+0.055)/1.055,vec3(2.4)),greaterThan(c,vec3(0.04045))); }
vec3 toSrgb(vec3 c) { return mix(c*12.92,1.055*pow(c,vec3(1.0/2.4))-0.055,greaterThan(c,vec3(0.0031308))); }
vec3 lit(vec3 c) {
    if(lightCount==0 || selfIllumination>=1.0) return c;
    vec3 world=(model*vec4(position,1)).xyz;
    vec3 n=hasNormals ? texelFetch(normalData,int(sourceId)).xyz : vec3(0);
#ifdef VGS_PACKED_LIGHTING
    n+=2.0*cross(vgsNormalRotation.xyz,cross(vgsNormalRotation.xyz,n)+vgsNormalRotation.w*n);
#endif
    // A cold or incomplete bake can leave records with no usable normal.
    if (dot(n,n)<=1e-12) return c;
    n=normalize(transpose(inverse(mat3(model)))*n);
    vec3 light=vec3(0);
    for(int i=0;i<8;++i) {
        if(i>=lightCount) break;
        vec3 l;float attenuation=1.0;
        if(lightPosition[i].w>0.5) l=-normalize(lightPosition[i].xyz);
        else {
            vec3 d=lightPosition[i].xyz-world;float d2=max(dot(d,d),1e-4);l=d*inversesqrt(d2);attenuation=1.0/d2;
            // Unreal's window: to nothing at the light's range.
            if(lightColour[i].a>0.0) {float r=d2/(lightColour[i].a*lightColour[i].a);float w=clamp(1.0-r*r,0.0,1.0);attenuation*=w*w;}
        }
        if(attenuation<=0.0 || dot(n,l)<=0.0 || !any(greaterThan(lightColour[i].rgb,vec3(0)))) continue;
        float visibility=useSelfShadows ? shadowVisibility(n,i) : 1.0;
        light+=lightColour[i].rgb*(attenuation*visibility*max(dot(n,l),0.0));
    }
    return clamp(toSrgb(toLinear(c)*mix(light,vec3(1),selfIllumination)),0.0,1.0);
}
#else
vec3 lit(vec3 c) { return c; }
#endif
vec3 shadedColor() {
    vec3 result=color;
    if(shCoefficients==0) return marked(lit(clamp(colourMatrix*result,0.0,1.0)));
    vec3 d=normalize(position-eyeLocal);
    float x=d.x,y=d.y,z=d.z;
    float basis[15];
    basis[0]=-0.4886025119*y; basis[1]=0.4886025119*z; basis[2]=-0.4886025119*x;
    basis[3]=1.0925484306*x*y; basis[4]=-1.0925484306*y*z;
    basis[5]=0.3153915653*(2*z*z-x*x-y*y); basis[6]=-1.0925484306*x*z;
    basis[7]=0.5462742153*(x*x-y*y);
    basis[8]=-0.5900435899*y*(3*x*x-y*y);
    basis[9]=2.8906114426*x*y*z;
    basis[10]=-0.4570457995*y*(4*z*z-x*x-y*y);
    basis[11]=0.3731763326*z*(2*z*z-3*x*x-3*y*y);
    basis[12]=-0.4570457995*x*(4*z*z-x*x-y*y);
    basis[13]=1.4453057213*z*(x*x-y*y);
    basis[14]=-0.5900435899*x*(x*x-3*y*y);
    if(blendSh) {
        uvec2 indices=texelFetch(blendIndices,int(sourceId)).rg;
        bool fromEnd=int(indices.x)<blendEndCount;
        int partner=int(indices.y)+(fromEnd ? blendEndCount : 0);
        float weight=fromEnd ? blendFraction : 1.0-blendFraction;
        for(int k=0;k<min(shCoefficients,shEvaluated);k++) {
            vec3 own=texelFetch(shData,int(indices.x)*shCoefficients+k).rgb,other=texelFetch(shData,partner*shCoefficients+k).rgb;
            result+=basis[k]*((1.0-weight)*own+weight*other);
        }
    } else for(int k=0;k<min(shCoefficients,shEvaluated);k++) result+=basis[k]*texelFetch(shData,int(sourceId)*shCoefficients+k).rgb;
    return marked(lit(clamp(colourMatrix*result,0.0,1.0)));
}
uniform float pointSize;
uniform samplerBuffer modifierData;
uniform int cropCount, greenCount;
uniform bool editingCrop, editShowsRed, showRemoved;
// 0 drawn, 1 removed, 2 removed but shown in red: by a crop while one is edited, or by any
// modifier in an inspection sheet that asks to see what is removed.
int removedByModifiers() {
    if(usePurgeMask && modifierVisibility<0.5) return showRemoved ? 2 : 1;
    vec3 world=(model*vec4(position,1)).xyz;
    if(cropCount>0) {
        // Inside some Keep crop (or there is none) and inside no Remove crop.
        bool anyKeep=false,insideKeep=false,insideRemove=false;
        for(int i=0;i<cropCount;++i) {
            int base=i*6;
            mat4 inverse=mat4(texelFetch(modifierData,base),texelFetch(modifierData,base+1),texelFetch(modifierData,base+2),texelFetch(modifierData,base+3));
            vec4 dimensions=texelFetch(modifierData,base+4);vec4 extent=texelFetch(modifierData,base+5);
            vec3 p=(inverse*vec4(world,1)).xyz;
            bool horizontal=dimensions.x>0.5 ? abs(p.x)<=extent.x && abs(p.z)<=extent.y
                : (p.x*p.x)/(dimensions.z*dimensions.z)+(p.z*p.z)/(extent.z*extent.z)<=1.0; // elliptic: radius X, radius Z
            bool inside=horizontal && p.y>=0.0 && p.y<=dimensions.y;
            if(dimensions.w>0.5) insideRemove=insideRemove||inside;
            else {anyKeep=true;insideKeep=insideKeep||inside;}
        }
        if(insideRemove || (anyKeep && !insideKeep)) return (editingCrop && editShowsRed) || showRemoved ? 2 : 1;
    }
    vec3 baseRgb=clamp(color,0.0,1.0);
    for(int i=0;i<greenCount;++i) {
        vec4 greenFilter=texelFetch(modifierData,cropCount*6+i);
        vec3 tested=greenFilter.z>0.5 ? clamp(colourMatrix*color,0.0,1.0) : baseRgb; // below a Color modifier: as Color leaves it
        vec3 rgb=greenFilter.w>0.5 ? mix(tested/12.92,pow((tested+0.055)/1.055,vec3(2.4)),greaterThan(tested,vec3(0.04045))) : tested;
        float maximum=max(rgb.r,max(rgb.g,rgb.b)),minimum=min(rgb.r,min(rgb.g,rgb.b)),chroma=maximum-minimum;
        if(chroma<=0.0 || maximum<=0.0) continue;
        float hue=maximum==rgb.r ? (rgb.g-rgb.b)/chroma : maximum==rgb.g ? 2.0+(rgb.b-rgb.r)/chroma : 4.0+(rgb.r-rgb.g)/chroma;
        hue*=60.0;if(hue<0.0) hue+=360.0;float distance=abs(hue-120.0);distance=min(distance,360.0-distance);
        if(chroma/maximum>=greenFilter.x && distance<=greenFilter.y) return showRemoved ? 2 : 1;
    }
    return 0;
}
// Colour code while a crop is edited: what the crops delete in red, what they keep
// lightened half way to white so the two read apart.
vec3 displayedColor(int removed) {
    return removed==2 ? mix(shadedColor(),vec3(0.94,0.16,0.24),0.8) : editingCrop && editShowsRed && cropCount>0 ? mix(shadedColor(),vec3(1.0),0.5) : shadedColor();
}
)GLSL";
static const char *pointMain = R"GLSL(
void main() {
    int removed=removedByModifiers();
    if(removed==1) {rgba=vec4(0);gl_Position=vec4(2,2,2,1);gl_PointSize=pointSize;return;}
    rgba=vec4(displayedColor(removed),1);
    gl_Position=projection*view*model*vec4(position,1);
    gl_PointSize=pointSize;
}
)GLSL";
// Gaussian splats, drawn as in 3DGS and PlayCanvas: one screen-aligned quad per splat, sized
// from its 3D covariance projected through the view (EWA), blended back to front. The records
// live in a texture buffer, four texels each; the instanced attribute is the draw order.
static const char *splatInputs = R"GLSL(
#version 330 core
layout(location=0) in vec2 corner;
uniform samplerBuffer splatData;
vec3 position; vec3 color; float sourceId; float modifierVisibility;
)GLSL";
static const char *splatMain = R"GLSL(
uniform float opacityScale; // the Colour modifiers' opacity factor
uniform vec2 viewportPixels;
uniform bool orthographic;
uniform bool antialiased;
uniform float bakeSize; // Bake anti-aliasing, in the capture's own units; 0 for none
out vec2 uv;
out vec4 projectedAxes;
mat3 rotationMatrix(vec4 q) { // xyzw
    q=normalize(q); float x=q.x,y=q.y,z=q.z,w=q.w;
    return mat3(1.0-2.0*(y*y+z*z), 2.0*(x*y+w*z), 2.0*(x*z-w*y),
                2.0*(x*y-w*z), 1.0-2.0*(x*x+z*z), 2.0*(y*z+w*x),
                2.0*(x*z+w*y), 2.0*(y*z-w*x), 1.0-2.0*(x*x+y*y));
}
void main() {
    projectedAxes=vec4(0);
    int record=gl_VertexID;
#ifdef VGS_LIGHTING
    // Trace neighbouring receivers together so their rays share BVH nodes.
    if(spatialOrder) record=int(texelFetch(selfShadowSplats,record*4+2).w);
#endif
    int base=int(record)*4;
    vec4 a=texelFetch(splatData,base), q=texelFetch(splatData,base+1), s=texelFetch(splatData,base+2), c=texelFetch(splatData,base+3);
    position=a.xyz; sourceId=s.w; color=c.rgb; modifierVisibility=c.a;
    vec4 culled=vec4(0,0,2,1);
    // Bake anti-aliasing, as the export writes it: every axis grows to sqrt(s^2+b^2), and the
    // opacity falls by the growth of the two largest - the footprint most views see, so a
    // flat splat seen face on keeps its opacity while needles and specks fade.
    vec3 scale=s.xyz; float opacity=min(1.0,a.w*opacityScale);
    if(bakeSize>0.0) {
        vec3 grown=sqrt(scale*scale+bakeSize*bakeSize), ratio=scale/max(grown,vec3(1e-30));
        opacity*=ratio.x*ratio.y*ratio.z/max(min(ratio.x,min(ratio.y,ratio.z)),1e-30); scale=grown;
    }
    int removed=removedByModifiers();
    if(removed==1 || opacity<1.0/255.0) {gl_Position=culled;return;}
    mat4 modelView=view*model;
    vec4 centre=modelView*vec4(position,1);
    vec4 clip=projection*centre;
    if(clip.w<=0.0 || (!orthographic && centre.z>-1e-4)) {gl_Position=culled;return;}
    // World covariance M*M^T with M = R*S, carried into the view (the model's scale included).
    mat3 M=rotationMatrix(q)*mat3(scale.x,0,0, 0,scale.y,0, 0,0,scale.z);
    mat3 W=mat3(modelView)*M;
    mat3 sigma=W*transpose(W);
    // Jacobian of the projection to pixels at the centre.
    vec2 focal=vec2(projection[0][0],projection[1][1])*viewportPixels*0.5;
    vec3 j0,j1;
    if(orthographic) {j0=vec3(focal.x,0,0);j1=vec3(0,focal.y,0);}
    else {float z=-centre.z; j0=vec3(focal.x/z,0,focal.x*centre.x/(z*z)); j1=vec3(0,focal.y/z,focal.y*centre.y/(z*z));}
    // Plus a 0.3 px^2 low-pass so sub-pixel splats still cover a pixel.
    float raw1=dot(j0,sigma*j0), off=dot(j0,sigma*j1), raw2=dot(j1,sigma*j1);
    float d1=raw1+0.3, d2=raw2+0.3;
    // Anti-aliasing compensation (Mip-Splatting; PlayCanvas GSPLAT_AA), for captures trained
    // with it: the low-pass widens a sub-pixel splat to a pixel, so its opacity falls by the
    // same factor. Such captures hold needle splats that otherwise draw as solid lines.
    float aaFactor=antialiased ? sqrt(max((raw1*raw2-off*off)/(d1*d2-off*off),0.0)) : 1.0;
    // The fragment's kernel never exceeds one. After AA compensation these
    // splats cannot reach even its alpha cutoff at their centre.
    if(opacity*aaFactor<1.0/255.0) {gl_Position=culled;return;}
    float mid=0.5*(d1+d2), radius=length(vec2(0.5*(d1-d2),off));
    float lambda1=mid+radius, lambda2=max(mid-radius,0.1);
    vec2 axis=vec2(off,lambda1-d1);
    axis=dot(axis,axis)>1e-12 ? normalize(axis) : (d1>=d2 ? vec2(1,0) : vec2(0,1));
    // The quad reaches 2*sqrt(2)*sigma, where the kernel exp(-4|uv|^2) is exp(-4).
    float limit=min(1024.0,min(viewportPixels.x,viewportPixels.y));
    float l1=min(2.0*sqrt(2.0*lambda1),limit), l2=min(2.0*sqrt(2.0*lambda2),limit);
    vec2 toClip=2.0/viewportPixels*clip.w;
    if(any(greaterThan(abs(clip.xy)-vec2(l1)*toClip,vec2(clip.w)))) {gl_Position=culled;return;}
    vec2 offset=corner.x*l1*axis+corner.y*l2*vec2(axis.y,-axis.x);
    projectedAxes=vec4(l1*axis*toClip,l2*vec2(axis.y,-axis.x)*toClip);
    gl_Position=clip+vec4(offset*toClip,0,0);
    uv=corner;
    rgba=vec4(displayedColor(removed),opacity*aaFactor);
}
)GLSL";
// The PGS editor's generated mesh: its albedo lit as the splats are (recordShading's lit()),
// opaque, with the normals of its vertices.
static const char *meshVertex = R"GLSL(
#version 330 core
layout(location=0) in vec3 position;
layout(location=1) in vec3 normal;
layout(location=2) in vec2 texcoord;
uniform mat4 model, view, projection;
uniform mat3 meshNormalMatrix;
out vec3 worldPosition, worldNormal;
out vec2 uv;
void main() {
    worldPosition=(model*vec4(position,1)).xyz;worldNormal=meshNormalMatrix*normal;uv=texcoord;
    gl_Position=projection*view*vec4(worldPosition,1);
}
)GLSL";
static const char *meshFragment = R"GLSL(
#version 330 core
in vec3 worldPosition, worldNormal;
in vec2 uv;
uniform sampler2D albedo;
uniform bool textured;
uniform bool shapeLight;
uniform vec3 keyLight;
uniform int lightCount;
uniform vec4 lightPosition[8], lightColour[8];
uniform float selfIllumination;
uniform vec3 eye;
out vec4 fragColor;
vec3 toLinear(vec3 c) { return mix(c/12.92,pow((c+0.055)/1.055,vec3(2.4)),greaterThan(c,vec3(0.04045))); }
vec3 toSrgb(vec3 c) { return mix(c*12.92,1.055*pow(c,vec3(1.0/2.4))-0.055,greaterThan(c,vec3(0.0031308))); }
void main() {
    vec3 c=textured ? texture(albedo,uv).rgb : vec3(0.78); // grey: light, to read the shape // the image is uploaded bottom row first, as OBJ coordinates count
    // Across a fold the vertex normals may cancel out: there the face's own, else normalize(0)
    // is NaN and the pixel black.
    vec3 n=dot(worldNormal,worldNormal)>1e-12 ? normalize(worldNormal) : normalize(cross(dFdx(worldPosition),dFdy(worldPosition)));
    if(!gl_FrontFacing) n=-n;
    if(shapeLight) {
        // To read the shape while sculpting: a key light from above and to the left of the view,
        // which turns with it, and a rim where the surface turns away.
        float facing=abs(dot(n,normalize(eye-worldPosition)));
        fragColor=vec4(c*(0.18+0.82*max(dot(n,keyLight),0.0))+vec3(0.12)*pow(max(1.0-facing,0.0),3.0),1);
        return;
    }
    if(lightCount==0) {
        // Unlit, the albedo alone would hide the shape: a head light shades it a little.
        fragColor=vec4(c*(0.6+0.4*abs(dot(n,normalize(eye-worldPosition)))),1);
        return;
    }
    vec3 light=vec3(0);
    for(int i=0;i<8;++i) {
        if(i>=lightCount) break;
        vec3 l;float attenuation=1.0;
        if(lightPosition[i].w>0.5) l=-normalize(lightPosition[i].xyz);
        else {
            vec3 d=lightPosition[i].xyz-worldPosition;float d2=max(dot(d,d),1e-4);l=d*inversesqrt(d2);attenuation=1.0/d2;
            if(lightColour[i].a>0.0) {float r=d2/(lightColour[i].a*lightColour[i].a);float w=clamp(1.0-r*r,0.0,1.0);attenuation*=w*w;}
        }
        light+=lightColour[i].rgb*(attenuation*max(dot(n,l),0.0));
    }
    // Self-illumination mixes the lit albedo with the albedo as it is, as on the splats.
    fragColor=vec4(clamp(toSrgb(toLinear(c)*mix(light,vec3(1),selfIllumination)),0.0,1.0),1);
}
)GLSL";
// Projection and SH evaluation are independent of the quad's corner. Transform
// feedback prepares them once per splat; the four draw vertices only expand it.
// OpenGL 3.3 is enough, including on the viewport's existing minimum context.
static const char *projectedSplatVertex=R"GLSL(
#version 330 core
layout(location=0) in vec2 corner;
layout(location=1) in uint record;
uniform samplerBuffer projectedData;
uniform samplerBuffer shadowOrder;
uniform bool spatialOrder;
out vec4 rgba;
out vec2 uv;
void main() {
    // Undo the spatial permutation before compositing in camera depth order.
    int slot=spatialOrder ? int(texelFetch(shadowOrder,int(record)*4+3).w) : int(record);
    int base=slot*3;
    vec4 centre=texelFetch(projectedData,base),axes=texelFetch(projectedData,base+1);
    gl_Position=centre+vec4(corner.x*axes.xy+corner.y*axes.zw,0,0);
    rgba=texelFetch(projectedData,base+2);uv=corner;
}
)GLSL";
// Packed playback (the viewer): the record comes from the decoder's packed chunk instead of
// the splatData buffer, evaluated here as the CPU evaluator does (vgsframe.cpp) and as the
// web viewer's READ_GLSL does. The chunk's textures are uploaded once per chunk; per frame
// only the shared tables' basis changes, computed on the worker (packedchunk.cpp). The SH
// coefficients are summed from the static and temporal codebooks the same way.
static const char *packedRecord = R"GLSL(
vec4 vgsNormalRotation=vec4(0,0,0,1);
uniform usamplerBuffer vgsSplatA, vgsSplatB, vgsSplatC, vgsPosSample, vgsRotSample, vgsPosTerms, vgsRotTerms, vgsShStaticIdx, vgsShTemporalIdx, vgsVisibility;
uniform samplerBuffer vgsShBooks, vgsBasis, vgsLuts, vgsColours;
// The editor's frames: what its modifiers made of each splat (0 none, else 1 + 254 x the
// visibility), a despill's base colours, and its transform of the SH coefficients.
uniform int vgsHasVisibility, vgsHasColours;
uniform mat3 vgsShMatrix;
uniform int vgsFrame, vgsSamples, vgsGroupCount, vgsSplats, vgsSh0Stride, vgsOpaStride;
uniform int vgsEntriesStatic, vgsEntriesTemporal, vgsBooksTemporal, vgsShPlanes;
uniform ivec4 vgsBasisOffset; // position, colour, opacity, rotation
uniform float vgsAlpha, vgsNormalized;
uniform vec4 vgsGroupA[8];    // end index, flags, position min, max
uniform vec4 vgsGroupB[8];    // first per-sample position and rotation texel
// 21 bits per axis over one range, x in the high bits and z in the low ones.
vec3 vgsUnpackPos(uvec2 w, float lo, float hi) {
    uint z=(w.x>>1)&0x1FFFFFu, y=(w.x>>22)|((w.y&0x7FFu)<<10), x=w.y>>11;
    return vec3(x,y,z)*((hi-lo)/2097151.0)+lo;
}
// Smallest three, stored wxyz, returned xyzw; the low bit negates the whole quaternion.
vec4 vgsUnpackQuat(uint w) {
    uint largest=w>>30;
    vec3 s=vec3(float((w>>20)&1023u)/1023.0*2.0-1.0, float((w>>10)&1023u)/1023.0*2.0-1.0, float((w>>1)&511u)/511.0*2.0-1.0)*0.70710678118654752;
    float o=sqrt(max(0.0,1.0-dot(s,s)));
    vec4 q=largest==0u ? vec4(o,s) : largest==1u ? vec4(s.x,o,s.y,s.z) : largest==2u ? vec4(s.x,s.y,o,s.z) : vec4(s,o);
    q*=(w&1u)!=0u ? -1.0 : 1.0;
    return vec4(q.yzw,q.x);
}
// One of five 12-bit residual codes in a 64-bit word; codes 3 and 4 straddle the halves.
uint vgsRq(uvec2 w, int k) {
    return k<2 ? (w.x>>uint(12*k))&4095u : k==2 ? ((w.x>>24)|((w.y&15u)<<8))&4095u : (w.y>>uint(12*k-32))&4095u;
}
vec4 vgsBasisAt(int band, int i) { return texelFetch(vgsBasis,vgsBasisOffset[band]+i); }
// a: position, opacity; q: rotation xyzw; s: scale, record; c: colour, visibility.
void fetchRecord(int index, out vec4 a, out vec4 q, out vec4 s, out vec4 c) {
    uvec4 A=texelFetch(vgsSplatA,index), B=texelFetch(vgsSplatB,index), C=texelFetch(vgsSplatC,index);
    s=vec4(0,0,0,float(index)); c=vec4(0,0,0,1); q=vec4(0,0,0,1); a=vec4(0);
    if(index>=vgsSplats || vgsFrame<int(A.w>>24) || vgsFrame+1>int(C.w>>24)) return; // not alive: opacity 0, culled
    if(vgsHasVisibility!=0) {
        uint v=texelFetch(vgsVisibility,index).r;
        if(v==0u) return; // not among the frame's points
        c.a=float(v-1u)/254.0;
    }
    int gi=vgsGroupCount-1;
    for(int i=0;i<8;++i) if(i<vgsGroupCount && index<int(vgsGroupA[i].x)) {gi=i;break;}
    int local=index-(gi==0 ? 0 : int(vgsGroupA[gi-1].x)), flags=int(vgsGroupA[gi].y);
    float lo=vgsGroupA[gi].z, hi=vgsGroupA[gi].w;
    vec3 p;
    if((flags&1)!=0) {
        int base=int(vgsGroupB[gi].x)+local*vgsSamples;
        vec3 p0=vgsUnpackPos(texelFetch(vgsPosSample,base+vgsFrame).rg,lo,hi), p1=vgsUnpackPos(texelFetch(vgsPosSample,base+vgsFrame+1).rg,lo,hi);
        p=p0+(p1-p0)*vgsNormalized; // normalised chunk time, as the runtime does
    } else {
        p=vgsUnpackPos(A.xy,lo,hi);
        int terms=int(C.z&255u);
        for(int k=0;k<4;++k) {
            if(k>=terms) break;
            uvec2 term=texelFetch(vgsPosTerms,int(C.x)+k).rg;
            p+=vgsBasisAt(0,int(term.x)).xyz*uintBitsToFloat(term.y);
        }
    }
    vec4 r;
    if((flags&2)!=0) {
        int base=int(vgsGroupB[gi].y)+local*vgsSamples;
        vec4 q0=vgsUnpackQuat(texelFetch(vgsRotSample,base+vgsFrame).r), q1=vgsUnpackQuat(texelFetch(vgsRotSample,base+vgsFrame+1).r);
        r=q0+(q1*(dot(q0,q1)<0.0 ? -1.0 : 1.0)-q0)*vgsAlpha;
    } else {
        vec4 base=vgsUnpackQuat(A.z), residual=vec4(0);
        int terms=int((C.z>>8)&255u);
        for(int k=0;k<5;++k) {if(k>=terms) break; residual+=vgsBasisAt(3,int(texelFetch(vgsRotTerms,int(C.y)+k).r));}
        float n2=dot(residual,residual);
        if(n2<1e-12) r=base;
        else {residual*=inversesqrt(n2); r=vec4(residual.w*base.xyz+base.w*residual.xyz+cross(residual.xyz,base.xyz),residual.w*base.w-dot(residual.xyz,base.xyz));}
    }
    q=r/max(length(r),1e-20);
    vgsNormalRotation=q;
    vec3 sh0=vec3(texelFetch(vgsLuts,int(C.w&255u)).g,texelFetch(vgsLuts,int((C.w>>8)&255u)).g,texelFetch(vgsLuts,int((C.w>>16)&255u)).g);
    float opacity=0.0;
    for(int k=0;k<5;++k) {
        sh0+=vgsBasisAt(1,k*vgsSh0Stride+int(vgsRq(B.xy,k))).xyz;
        opacity+=vgsBasisAt(2,k*vgsOpaStride+int(vgsRq(B.zw,k))).x;
    }
    // The optional per-splat opacity factor in the words' top nibbles: 2^(-code/16).
    float factor=exp2(-float((B.w>>28)|((B.y>>28)<<4))/16.0);
    a=vec4(p,clamp(opacity,0.0,1.0)*factor);
    s.xyz=vec3(texelFetch(vgsLuts,int(A.w&255u)).r,texelFetch(vgsLuts,int((A.w>>8)&255u)).r,texelFetch(vgsLuts,int((A.w>>16)&255u)).r);
    c.rgb=vgsHasColours!=0 ? texelFetch(vgsColours,index).rgb : vec3(0.5)+0.28209479177387814*sh0;
}
// One word per plane carries three coefficients' codebook indices.
vec3 recordSh(int index, int co) {
    int word=(co/3)*vgsSplats+index; uint shift=uint(20-10*(co%3));
    int si=int((texelFetch(vgsShStaticIdx,word).r>>shift)&1023u), ti=int((texelFetch(vgsShTemporalIdx,word).r>>shift)&1023u);
    return vgsShMatrix*(texelFetch(vgsShBooks,co*vgsEntriesStatic+si).xyz+texelFetch(vgsShBooks,vgsBooksTemporal+vgsFrame*vgsShPlanes*3*vgsEntriesTemporal+co*vgsEntriesTemporal+ti).xyz);
}
)GLSL";
static const char *splatFragment = R"GLSL(
#version 330 core
in vec4 rgba;
in vec2 uv;
out vec4 fragColor;
void main() {
    float A=dot(uv,uv);
    if(A>1.0) discard;
    // Normalised so the kernel reaches exactly zero at the quad's edge.
    float alpha=(exp(-4.0*A)-exp(-4.0))/(1.0-exp(-4.0))*rgba.a;
    if(alpha<1.0/255.0) discard;
    fragColor=vec4(rgba.rgb*alpha,alpha); // premultiplied
}
)GLSL";
static const char *pointFragment = R"GLSL(
#version 330 core
in vec4 rgba;
out vec4 fragColor;
void main() {
    vec2 p=gl_PointCoord*2.0-1.0;
    if(dot(p,p)>1.0) discard;
    fragColor=rgba;
}
)GLSL";
static const char *gridVertex = R"GLSL(
#version 330 core
layout(location=0) in vec3 position;
layout(location=1) in vec3 color;
uniform mat4 mvp;
uniform vec3 offset; // the sliding floor; zero for everything else
out vec3 rgb;
out vec2 ground;
void main() { vec3 p=position+offset; gl_Position=mvp*vec4(p,1); rgb=color; ground=p.xz; }
)GLSL";
static const char *gridFragment = R"GLSL(
#version 330 core
in vec3 rgb;
in vec2 ground;
uniform vec2 greyMap; // scale, offset for neutral grid lines; coloured axes and gizmos pass through
uniform vec2 fade;    // start, end radius; end 0 disables it
uniform vec3 fadeColour;
out vec4 fragColor;
void main() {
    vec3 c=rgb; if (c.r==c.g && c.g==c.b) c=vec3(greyMap.y+c.r*greyMap.x);
    // A sliding floor is finite: its edge would be seen arriving, so it fades into the background.
    if (fade.y>0.0) c=mix(c,fadeColour,smoothstep(fade.x,fade.y,length(ground)));
    fragColor=vec4(c,1);
}
)GLSL";

static const char *ghostVertex=R"GLSL(
#version 330 core
layout(location=0) in vec3 position;
uniform mat4 viewProjection;
uniform float pointSize;
out vec4 rgba;
void main() {gl_Position=viewProjection*vec4(position,1);gl_PointSize=pointSize;rgba=vec4(1);}
)GLSL";
static const char *ghostCompositeVertex=R"GLSL(
#version 330 core
out vec2 uv;
void main() {
    vec2 p=gl_VertexID==0 ? vec2(-1,-1) : gl_VertexID==1 ? vec2(3,-1) : vec2(-1,3);
    uv=(p+1)*0.5;gl_Position=vec4(p,0,1);
}
)GLSL";
static const char *ghostCompositeFragment=R"GLSL(
#version 330 core
in vec2 uv;
uniform sampler2D ghostMask;
uniform float outlineWidth;
uniform float ghostOpacity;
out vec4 fragColor;
void main() {
    vec2 texel=outlineWidth/vec2(textureSize(ghostMask,0));
    float centre=texture(ghostMask,uv).a;
    float coverage=centre*4.0;
    for(int y=-1;y<=1;++y) for(int x=-1;x<=1;++x) {
        if(x==0 && y==0) continue;
        coverage+=texture(ghostMask,uv+vec2(x,y)*texel).a*((x==0 || y==0) ? 2.0 : 1.0);
    }
    coverage/=16.0;
    float opacity=min(1.0,ghostOpacity*(centre+max(0.0,centre-coverage)*0.55+(1.0-centre)*coverage*0.4));
    if(opacity<0.005) discard;
    fragColor=vec4(1,1,1,opacity);
}
)GLSL";
// Back to front by view depth: a 16-bit counting sort, linear in the splat count. Splats
// that `keep` leaves out are not in the order at all.
// Positions are `stride` floats apart: a PointVertex's, or a packed frame's bare xyz.
static void sortBackToFront(const float *positions,size_t count,size_t stride,const QMatrix4x4 &modelView,const std::vector<uint8_t> *keep,
                            std::vector<float> &depths,std::vector<uint32_t> &order) {
    const float r0 = modelView(2,0), r1 = modelView(2,1), r2 = modelView(2,2), r3 = modelView(2,3);
    depths.resize(count);
    float lowest = std::numeric_limits<float>::max(), highest = std::numeric_limits<float>::lowest();
    for (size_t i=0; i<count; ++i) {
        const auto *p = positions+i*stride;
        const float z = r0*p[0]+r1*p[1]+r2*p[2]+r3; depths[i] = z;
        lowest = std::min(lowest,z); highest = std::max(highest,z);
    }
    constexpr int bins = 65536;
    const float scale = highest>lowest ? float(bins-1)/(highest-lowest) : 0;
    std::vector<uint32_t> counts(bins+1,0), keys(count);
    for (size_t i=0; i<count; ++i) {
        if (keep && !(*keep)[i]) {keys[i] = bins; continue;}
        // The view looks down -Z: the most negative depth is the farthest, drawn first.
        keys[i] = uint32_t((depths[i]-lowest)*scale); ++counts[keys[i]];
    }
    uint32_t total = 0;
    for (int b=0; b<bins; ++b) {const uint32_t c = counts[b]; counts[b] = total; total += c;}
    order.resize(total);
    for (size_t i=0; i<count; ++i) if (keys[i]<bins) order[counts[keys[i]]++] = uint32_t(i);
}
static_assert(offsetof(PointVertex,position)==0 && sizeof(PointVertex)%sizeof(float)==0);
static void sortBackToFront(const std::vector<PointVertex> &points,const QMatrix4x4 &modelView,const std::vector<uint8_t> *keep,
                            std::vector<float> &depths,std::vector<uint32_t> &order) {
    sortBackToFront(points.empty() ? nullptr : points[0].position,points.size(),sizeof(PointVertex)/sizeof(float),modelView,keep,depths,order);
}
// A packed frame sorts its decoder positions and leaves out the splats not alive at it.
static void sortBackToFront(const RenderFrame &frame,const QMatrix4x4 &modelView,std::vector<float> &depths,std::vector<uint32_t> &order) {
    if (!frame.packed) {sortBackToFront(frame.points,modelView,nullptr,depths,order);return;}
    const auto &p=*frame.packed;
    sortBackToFront(p.positions.data(),p.positions.size()/3,3,modelView,&p.alive,depths,order);
}
// Sorts on its own thread so orbiting never waits for it: the viewport keeps drawing the last
// order, which only lags the view by a frame or two. Only the latest request matters; one
// superseded before it starts is dropped. The frame is shared and only read.
class SplatSorter {
public:
    struct Result {quint64 serial = 0; QMatrix4x4 modelView; std::vector<uint32_t> order;};
    explicit SplatSorter(std::function<void()> ready) : ready_(std::move(ready)), thread_([this] {run();}) {}
    ~SplatSorter() {
        {std::lock_guard<std::mutex> lock(mutex_); stop_ = true;}
        wake_.notify_one(); thread_.join();
    }
    void request(FramePtr frame,quint64 serial,const QMatrix4x4 &modelView) {
        {std::lock_guard<std::mutex> lock(mutex_); pending_ = Request{std::move(frame),serial,modelView};}
        wake_.notify_one();
    }
    bool take(Result &out) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!result_) return false;
        out = std::move(*result_); result_.reset(); return true;
    }
private:
    struct Request {FramePtr frame; quint64 serial = 0; QMatrix4x4 modelView;};
    void run() {
        std::vector<float> depths;
        for (;;) {
            Request job;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                wake_.wait(lock,[this] {return stop_ || pending_.has_value();});
                if (stop_) return;
                job = std::move(*pending_); pending_.reset();
            }
            Result done{job.serial,job.modelView,{}};
            sortBackToFront(*job.frame,job.modelView,depths,done.order);
            job.frame.reset();
            {std::lock_guard<std::mutex> lock(mutex_); result_ = std::move(done);}
            ready_();
        }
    }
    std::function<void()> ready_;
    std::mutex mutex_;
    std::condition_variable wake_;
    std::optional<Request> pending_;
    std::optional<Result> result_;
    bool stop_ = false;
    std::thread thread_; // last: it starts once everything above exists
};
Viewport::Viewport(QWidget *parent) : QOpenGLWidget(parent) {
    // A finished sort repaints on the GUI thread; the context drops it once the viewport is gone.
    sorter_ = std::make_unique<SplatSorter>([this] {QMetaObject::invokeMethod(this,[this] {update();},Qt::QueuedConnection);});
    // Four samples per pixel: the gizmo's squares and arrows, crop wires and grid lines
    // otherwise step visibly along every diagonal edge. Only this widget pays for it.
    QSurfaceFormat surface = format(); surface.setSamples(4); setFormat(surface);
    setMinimumSize(400, 300); setFocusPolicy(Qt::StrongFocus);
    // The double-click glide: 0.4 s of smoothstep, only the pivot moving.
    focusTimer_.setInterval(16);
    connect(&focusTimer_, &QTimer::timeout, this, [this] {
        const double t = std::min(1.0, focusClock_.elapsed() / 400.0), s = t*t*(3 - 2*t);
        camera_.target = focusFrom_ + (focusTo_ - focusFrom_)*float(s);
        if (t >= 1) focusTimer_.stop();
        update(); emit cameraChanged();
    });
    orbitInertiaTimer_.setInterval(16);
    orbitInertiaTimer_.setTimerType(Qt::PreciseTimer);
    connect(&orbitInertiaTimer_,&QTimer::timeout,this,[this] {
        const float seconds=std::min(0.05f,float(orbitInertiaClock_.restart()/1000.0));
        if (seconds<=0) return;
        orbit(orbitVelocity_.x()*seconds,orbitVelocity_.y()*seconds);
        orbitVelocity_*=std::exp(-seconds/0.1f);
        if (orbitVelocity_.length()<2.f) orbitInertiaTimer_.stop();
        emit cameraChanged();
    });
    setMouseTracking(true);
    viewCube_ = new ViewCube(this); viewCube_->move(width()-viewCube_->width()-12,12);
    statistics_=new QLabel(this);statistics_->setObjectName("viewportStatistics");statistics_->move(18,12);
    statistics_->setAttribute(Qt::WA_TransparentForMouseEvents);statistics_->setStyleSheet(QString("color: %1; font-family: 'Segoe UI'; font-size: 9pt; background: transparent;").arg(overlayText().name()));
    connect(this,&QOpenGLWidget::frameSwapped,this,[this] {
        ++presentedFrames_;
        if (playbackPlaying_ && frame_ && presentedFrameSerial_ != frameSerial_) ++playbackFrames_;
        presentedFrameSerial_=frameSerial_;
    });
    performanceTimer_.setInterval(500);
    connect(&performanceTimer_,&QTimer::timeout,this,[this] {
        const double seconds=performanceClock_.restart()/1000.0;
        if (seconds > 0) {
            // A few paints from the overlay or window manager are not continuous rendering.
            viewportIdle_=!playbackPlaying_ && presentedFrames_<5;
            presentedSamples_[performanceSampleIndex_]=presentedFrames_;
            playbackSamples_[performanceSampleIndex_]=playbackFrames_;
            elapsedSamples_[performanceSampleIndex_]=seconds;
            performanceSampleIndex_=(performanceSampleIndex_+1)%int(elapsedSamples_.size());
            performanceSampleCount_=std::min(performanceSampleCount_+1,int(elapsedSamples_.size()));
            int presented=0,played=0;double elapsed=0;
            for (int i=0;i<performanceSampleCount_;++i) {
                presented+=presentedSamples_[i];played+=playbackSamples_[i];elapsed+=elapsedSamples_[i];
            }
            viewportFps_=presented/elapsed;
            playbackFps_=playbackPlaying_ ? played/elapsed : 0;
        }
        presentedFrames_=playbackFrames_=0;
        updateStatistics();
    });
    performanceClock_.start();performanceTimer_.start();
    connect(viewCube_,&ViewCube::viewSelected,this,[this](ViewPreset preset) { setViewPreset(preset); setFocus(); });
    connect(viewCube_,&ViewCube::lightBackgroundSelected,this,[this](bool light) { setLightBackground(light); setFocus(); });
}
Viewport::~Viewport() { sorter_.reset(); cleanup(); } // the sorting thread ends before anything it calls
bool Viewport::event(QEvent *event) {
    if (event->type()==QEvent::ShortcutOverride) {
        auto *key = static_cast<QKeyEvent *>(event);
        if (key->modifiers() & Qt::KeypadModifier) { key->accept(); return true; }
    }
    return QOpenGLWidget::event(event);
}
void Viewport::cleanup() {
    if (!initialized_) return;
    makeCurrent();
    pointShader_.reset(); gridShader_.reset(); splatShader_.reset();splatPrepareShader_.reset();
    if (splatPackedShader_) {glDeleteBuffers(GLsizei(packedBuffers_.size()),packedBuffers_.data());glDeleteTextures(GLsizei(packedTextures_.size()),packedTextures_.data());}
    splatPackedShader_.reset();packedBuffers_={};packedTextures_={};uploadedPackedChunk_.reset();uploadedPackedBasis_.reset();uploadedPackedExtras_.reset();uploadedPackedNormals_.reset();drawnPacked_.reset();drawnPackedSerial_=0;
    glDeleteVertexArrays(1,&splatPrepareVao_);glDeleteBuffers(1,&projectedBuffer_);glDeleteTextures(1,&projectedTexture_);
    glDeleteBuffers(1,&blendSourceBuffer_);glDeleteTextures(1,&blendSourceTexture_);glDeleteBuffers(1,&blendIndexBuffer_);glDeleteTextures(1,&blendIndexTexture_);uploadedBlendSources_.reset();
    glDeleteVertexArrays(1,&splatVao_); glDeleteBuffers(1,&cornerBuffer_); glDeleteBuffers(1,&orderBuffer_);
    glDeleteBuffers(1,&splatBuffer_); glDeleteTextures(1,&splatTexture_);
    ghostFramebuffer_.reset();ghostShader_.reset();ghostCompositeShader_.reset();
    glDeleteBuffers(1,&ghostBuffer_);glDeleteVertexArrays(1,&ghostVao_);glDeleteVertexArrays(1,&ghostCompositeVao_);
    glDeleteBuffers(1, &buffer_); glDeleteBuffers(1, &shBuffer_);
    glDeleteBuffers(1,&modifierBuffer_);glDeleteTextures(1,&modifierTexture_);
    glDeleteTextures(1, &shTexture_); glDeleteVertexArrays(1, &vao_);
    glDeleteBuffers(1, &gridBuffer_); glDeleteVertexArrays(1, &gridVao_);
    glDeleteBuffers(1, &markerBuffer_); glDeleteVertexArrays(1, &markerVao_);
    glDeleteBuffers(1, &fineBuffer_); glDeleteVertexArrays(1, &fineVao_);
    glDeleteBuffers(1, &gizmoBuffer_); glDeleteVertexArrays(1, &gizmoVao_);
    if (lighting_) {
        meshShader_.reset();glDeleteBuffers(1,&normalBuffer_);glDeleteTextures(1,&normalTexture_);
        glDeleteBuffers(1,&selfShadowBuffer_);glDeleteTextures(1,&selfShadowTexture_);glDeleteBuffers(1,&selfShadowPrimitiveBuffer_);glDeleteTextures(1,&selfShadowPrimitiveTexture_);selfShadowBuffer_=selfShadowTexture_=selfShadowPrimitiveBuffer_=selfShadowPrimitiveTexture_=0;selfShadowMaskValid_=false;
        glDeleteVertexArrays(1,&meshVao_);glDeleteBuffers(1,&meshVertexBuffer_);glDeleteBuffers(1,&meshIndexBuffer_);glDeleteTextures(1,&meshTexture_);
        normalBuffer_=normalTexture_=meshVao_=meshVertexBuffer_=meshIndexBuffer_=meshTexture_=0;meshDirty_=true;
    }
    initialized_ = false; doneCurrent();
}
void Viewport::initializeGL() {
    if (!initializeOpenGLFunctions()) {
        error_ = tr("The viewport requires OpenGL 3.3."); emit renderFailed(error_); return;
    }
    initialized_ = true;
    // A context rebuild (including enabling lighting on an already drawn capture)
    // recreated every buffer. Cached CPU upload/sort identities cannot stand for them.
    frameDirty_=splatsDirty_=true;sortedSerial_=requestedSerial_=0;orderComplete_=false;++frameSerial_;
    connect(context(), &QOpenGLContext::aboutToBeDestroyed, this, &Viewport::cleanup, Qt::DirectConnection);
    auto build = [&](std::unique_ptr<QOpenGLShaderProgram> &program, const char *vertex, const char *fragment,bool feedback=false) {
        program = std::make_unique<QOpenGLShaderProgram>();
        const bool compiled=program->addShaderFromSourceCode(QOpenGLShader::Vertex, vertex) &&
            (!fragment || program->addShaderFromSourceCode(QOpenGLShader::Fragment, fragment));
        if (compiled && feedback) {
            const char *varyings[]={"gl_Position","projectedAxes","rgba"};
            glTransformFeedbackVaryings(program->programId(),3,varyings,GL_INTERLEAVED_ATTRIBS);
        }
        if (!compiled || !program->link()) {
            error_ = program->log(); emit renderFailed(error_); return false;
        }
        return true;
    };
    // Both float and packed records can be lit during the prepare pass.
    const QByteArray shading=(lighting_ ? QByteArray("#define VGS_LIGHTING\n") : QByteArray())+recordShading;
    const QByteArray pointVertex = QByteArray(pointInputs)+shading+pointMain;
    QByteArray prepareInputs(splatInputs);
    prepareInputs.replace("layout(location=0) in vec2 corner;","const vec2 corner=vec2(0);");
    const QByteArray splatVertex = prepareInputs+shading+splatMain;
    if (lighting_) {
        if (!build(meshShader_,meshVertex,meshFragment)) return;
        glGenBuffers(1,&normalBuffer_);glGenTextures(1,&normalTexture_);
        glGenBuffers(1,&selfShadowBuffer_);glGenTextures(1,&selfShadowTexture_);selfShadowGeometryDirty_=selfShadowMaskDirty_=true;selfShadowMaskValid_=false;
        glGenBuffers(1,&selfShadowPrimitiveBuffer_);glGenTextures(1,&selfShadowPrimitiveTexture_);
        glGenVertexArrays(1,&meshVao_);glGenBuffers(1,&meshVertexBuffer_);glGenBuffers(1,&meshIndexBuffer_);glGenTextures(1,&meshTexture_);
        glBindVertexArray(meshVao_);glBindBuffer(GL_ARRAY_BUFFER,meshVertexBuffer_);glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,meshIndexBuffer_);
        for (GLuint i=0;i<3;++i) glEnableVertexAttribArray(i);
        glVertexAttribPointer(0,3,GL_FLOAT,GL_FALSE,8*sizeof(float),nullptr);
        glVertexAttribPointer(1,3,GL_FLOAT,GL_FALSE,8*sizeof(float),reinterpret_cast<void *>(3*sizeof(float)));
        glVertexAttribPointer(2,2,GL_FLOAT,GL_FALSE,8*sizeof(float),reinterpret_cast<void *>(6*sizeof(float)));
        glBindVertexArray(0);meshDirty_=true;
    }
    if (!build(pointShader_, pointVertex.constData(), pointFragment) || !build(gridShader_, gridVertex, gridFragment)) return;
    if (!build(splatPrepareShader_, splatVertex.constData(), nullptr,true) || !build(splatShader_,projectedSplatVertex,splatFragment)) return;
    glGenVertexArrays(1,&splatPrepareVao_);glGenBuffers(1,&projectedBuffer_);glGenTextures(1,&projectedTexture_);
    {
        // The same prepare pass, its record and SH read from a packed chunk. Optional: a context
        // that cannot build it plays the floats way.
        const QByteArray fetch="vec4 a=texelFetch(splatData,base), q=texelFetch(splatData,base+1), s=texelFetch(splatData,base+2), c=texelFetch(splatData,base+3);";
        const QByteArray shFetch="result+=basis[k]*texelFetch(shData,int(sourceId)*shCoefficients+k).rgb;";
        const QByteArray packedLighting=lighting_ ? QByteArray("#define VGS_LIGHTING\n#define VGS_PACKED_LIGHTING\n") : QByteArray();
        QByteArray packedVertex=prepareInputs+packedLighting+packedRecord+recordShading+splatMain;
        if (packedVertex.contains(fetch) && packedVertex.contains(shFetch)) {
            packedVertex.replace(fetch,"vec4 a,q,s,c; fetchRecord(int(record),a,q,s,c);");
            packedVertex.replace(shFetch,"result+=basis[k]*recordSh(int(sourceId),k);");
            auto program=std::make_unique<QOpenGLShaderProgram>();
            const char *varyings[]={"gl_Position","projectedAxes","rgba"};
            bool ok=program->addShaderFromSourceCode(QOpenGLShader::Vertex,packedVertex);
            if (ok) {glTransformFeedbackVaryings(program->programId(),3,varyings,GL_INTERLEAVED_ATTRIBS);ok=program->link();}
            if (ok) {
                program->bind();
                const char *samplers[]={"vgsSplatA","vgsSplatB","vgsSplatC","vgsPosSample","vgsRotSample","vgsPosTerms","vgsRotTerms","vgsShStaticIdx","vgsShTemporalIdx","vgsShBooks","vgsBasis","vgsLuts","vgsVisibility","vgsColours"};
                for (int i=0;i<14;++i) program->setUniformValue(samplers[i],4+i);
                program->release();splatPackedShader_=std::move(program);
                glGenBuffers(GLsizei(packedBuffers_.size()),packedBuffers_.data());glGenTextures(GLsizei(packedTextures_.size()),packedTextures_.data());
            } else qWarning("Packed splat shader unavailable: %s",qPrintable(program->log()));
        }
    }
    glGenBuffers(1,&blendSourceBuffer_);glGenTextures(1,&blendSourceTexture_);glGenBuffers(1,&blendIndexBuffer_);glGenTextures(1,&blendIndexTexture_);
    gridShader_->bind(); gridShader_->setUniformValue("greyMap",QVector2D(1,0)); gridShader_->release();
    if (!build(ghostShader_,ghostVertex,pointFragment) || !build(ghostCompositeShader_,ghostCompositeVertex,ghostCompositeFragment)) return;
    glGenVertexArrays(1,&ghostVao_);glGenBuffers(1,&ghostBuffer_);glGenVertexArrays(1,&ghostCompositeVao_);
    glBindVertexArray(ghostVao_);glBindBuffer(GL_ARRAY_BUFFER,ghostBuffer_);glEnableVertexAttribArray(0);glVertexAttribPointer(0,3,GL_FLOAT,GL_FALSE,sizeof(GhostPoint),nullptr);ghostDirty_=true;
    glGenVertexArrays(1, &vao_); glGenBuffers(1, &buffer_);
    glGenBuffers(1, &shBuffer_); glGenTextures(1, &shTexture_);
    glGenBuffers(1,&modifierBuffer_);glGenTextures(1,&modifierTexture_);
    glBindVertexArray(vao_); glBindBuffer(GL_ARRAY_BUFFER, buffer_);
    const int widths[] = {3, 3, 1};
    const size_t offsets[] = {offsetof(PointVertex, position), offsetof(PointVertex, color), offsetof(PointVertex, id)};
    for (GLuint i = 0; i < 3; ++i) {
        glEnableVertexAttribArray(i);
        glVertexAttribPointer(i, widths[i], GL_FLOAT, GL_FALSE, sizeof(PointVertex), reinterpret_cast<void *>(offsets[i]));
        glVertexAttribDivisor(i, 0);
    }
    struct LineVertex { float p[3], c[3]; };
    glEnableVertexAttribArray(3);glVertexAttribPointer(3,1,GL_FLOAT,GL_FALSE,sizeof(PointVertex),reinterpret_cast<void *>(offsetof(PointVertex,modifierVisibility)));
    std::vector<LineVertex> lines;
    auto line = [&](QVector3D a, QVector3D b, QVector3D c) {
        lines.push_back({{a.x(),a.y(),a.z()}, {c.x(),c.y(),c.z()}});
        lines.push_back({{b.x(),b.y(),b.z()}, {c.x(),c.y(),c.z()}});
    };
    for (int i = -20; i <= 20; ++i) {
        const float shade = i % 5 == 0 ? 0.22f : 0.14f;
        if (i == 0) {
            // Reserve the positive X/Z segments for the coloured axes.
            line({0,0,-20}, {0,0,0}, {shade,shade,shade});
            line({0,0,2}, {0,0,20}, {shade,shade,shade});
            line({-20,0,0}, {0,0,0}, {shade,shade,shade});
            line({2,0,0}, {20,0,0}, {shade,shade,shade});
        } else {
            line({float(i),0,-20}, {float(i),0,20}, {shade,shade,shade});
            line({-20,0,float(i)}, {20,0,float(i)}, {shade,shade,shade});
        }
    }
    // Restore these grid segments only when coloured axes are hidden.
    line({0,0,0}, {2,0,0}, {0.22f,0.22f,0.22f});
    line({0,0,0}, {0,0,2}, {0.22f,0.22f,0.22f});
    line({0,0,0}, {2,0,0}, {0.9f,0.25f,0.28f});
    line({0,0,0}, {0,2,0}, {0.3f,0.8f,0.45f});
    line({0,0,0}, {0,0,2}, {0.25f,0.5f,0.95f});
    gridVertices_ = int(lines.size());
    glGenVertexArrays(1, &gridVao_); glGenBuffers(1, &gridBuffer_);
    glBindVertexArray(gridVao_); glBindBuffer(GL_ARRAY_BUFFER, gridBuffer_);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(lines.size() * sizeof(LineVertex)), lines.data(), GL_STATIC_DRAW);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(LineVertex), nullptr);
    glEnableVertexAttribArray(1); glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(LineVertex), reinterpret_cast<void *>(3*sizeof(float)));
    // The front marker: a chevron flat on the floor pointing +Z, 20 cm wide, in the middle of
    // the cell past the metre line (z 1.23 to 1.43) so it touches no cross line; the centre
    // line runs along its axis. A 4 cm band, solid so it holds its weight at any distance, a
    // lighter grey than the major lines. It sits a few millimetres up and is drawn after the
    // floor, so the line beneath it never shows through.
    const float markerGrey = 0.3f, lift = 0.004f, halfWidth = 0.1f, back = 1.27f, depth = 0.16f, band = 0.04f;
    const QVector3D outerLeft(-halfWidth,lift,back),tip(0,lift,back+depth),outerRight(halfWidth,lift,back);
    const QVector3D innerLeft(-halfWidth,lift,back-band),innerTip(0,lift,back+depth-band),innerRight(halfWidth,lift,back-band);
    std::vector<LineVertex> marker;
    for (const auto &p:{outerLeft,tip,innerTip, outerLeft,innerTip,innerLeft, tip,outerRight,innerRight, tip,innerRight,innerTip})
        marker.push_back({{p.x(),p.y(),p.z()},{markerGrey,markerGrey,markerGrey}});
    markerVertices_=int(marker.size());
    // The origin: a 10 cm square round 0 0 0, square to the grid and drawn like its lines -
    // one pixel, the minor lines' grey - so it marks the spot without weighing on the
    // capture's feet; the centre lines cross inside it.
    const float originHalf=0.05f,originGrey=0.14f;
    const QVector3D originCorners[4]={{-originHalf,lift,-originHalf},{originHalf,lift,-originHalf},{originHalf,lift,originHalf},{-originHalf,lift,originHalf}};
    for (int i=0;i<4;++i) for (const auto &p:{originCorners[i],originCorners[(i+1)%4]}) marker.push_back({{p.x(),p.y(),p.z()},{originGrey,originGrey,originGrey}});
    glGenVertexArrays(1,&markerVao_);glGenBuffers(1,&markerBuffer_);
    glBindVertexArray(markerVao_);glBindBuffer(GL_ARRAY_BUFFER,markerBuffer_);
    glBufferData(GL_ARRAY_BUFFER,GLsizeiptr(marker.size()*sizeof(LineVertex)),marker.data(),GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);glVertexAttribPointer(0,3,GL_FLOAT,GL_FALSE,sizeof(LineVertex),nullptr);
    glEnableVertexAttribArray(1);glVertexAttribPointer(1,3,GL_FLOAT,GL_FALSE,sizeof(LineVertex),reinterpret_cast<void *>(3*sizeof(float)));
    // Quarter-metre lines between the metre ones, shown only while a capture walks.
    std::vector<LineVertex> fine;
    for (int i = -80; i <= 80; ++i) {
        if (i % 4 == 0) continue;
        const float at = float(i) * 0.25f, shade = 0.09f;
        fine.push_back({{at,0,-20},{shade,shade,shade}}); fine.push_back({{at,0,20},{shade,shade,shade}});
        fine.push_back({{-20,0,at},{shade,shade,shade}}); fine.push_back({{20,0,at},{shade,shade,shade}});
    }
    fineVertices_ = int(fine.size());
    glGenVertexArrays(1, &fineVao_); glGenBuffers(1, &fineBuffer_);
    glBindVertexArray(fineVao_); glBindBuffer(GL_ARRAY_BUFFER, fineBuffer_);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(fine.size() * sizeof(LineVertex)), fine.data(), GL_STATIC_DRAW);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(LineVertex), nullptr);
    glEnableVertexAttribArray(1); glVertexAttribPointer(1, 3, GL_FLOAT, GL_FALSE, sizeof(LineVertex), reinterpret_cast<void *>(3*sizeof(float)));
    // Splats: a unit quad per instance, its record taken from the per-instance draw order.
    glGenVertexArrays(1,&splatVao_); glGenBuffers(1,&cornerBuffer_); glGenBuffers(1,&orderBuffer_);
    glGenBuffers(1,&splatBuffer_); glGenTextures(1,&splatTexture_);
    glBindVertexArray(splatVao_); glBindBuffer(GL_ARRAY_BUFFER,cornerBuffer_);
    const float corners[] = {-1,-1, 1,-1, -1,1, 1,1};
    glBufferData(GL_ARRAY_BUFFER,sizeof(corners),corners,GL_STATIC_DRAW);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0,2,GL_FLOAT,GL_FALSE,0,nullptr);
    glBindBuffer(GL_ARRAY_BUFFER,orderBuffer_);
    glEnableVertexAttribArray(1); glVertexAttribIPointer(1,1,GL_UNSIGNED_INT,0,nullptr); glVertexAttribDivisor(1,1);
    splatsDirty_ = true;
    glGenVertexArrays(1,&gizmoVao_); glGenBuffers(1,&gizmoBuffer_);
    glBindVertexArray(gizmoVao_); glBindBuffer(GL_ARRAY_BUFFER,gizmoBuffer_);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0,3,GL_FLOAT,GL_FALSE,sizeof(LineVertex),nullptr);
    glEnableVertexAttribArray(1); glVertexAttribPointer(1,3,GL_FLOAT,GL_FALSE,sizeof(LineVertex),reinterpret_cast<void *>(3*sizeof(float)));
    glBindVertexArray(0);
    frameDirty_ = true;
}
QMatrix4x4 Viewport::viewMatrix() const {
    return camera_.viewMatrix();
}
void Viewport::setFloorScroll(bool walking, double distance) {
    if (walking_ == walking && walkDistance_ == distance) return;
    walking_ = walking; walkDistance_ = distance; update();
}
QMatrix4x4 Viewport::projectionMatrix() const {
    QMatrix4x4 projection;
    const float aspect = float(width())/std::max(1,height()), far = std::max(1000.0f,camera_.distance*100);
    if (camera_.orthographic && camera_.preset!=ViewPreset::Free) {
        const float halfHeight = camera_.distance*std::tan(qDegreesToRadians(22.5f));
        projection.ortho(-halfHeight*aspect,halfHeight*aspect,-halfHeight,halfHeight,0.0001f,far);
    } else projection.perspective(45,aspect,std::max(0.0001f,camera_.distance/1000),far);
    return projection;
}
void Viewport::paintGL() {
    if (!initialized_) return;
    frameTimings_={};
    QPainter painter(this);
    painter.beginNativePainting();
    // QPainter turns multisampling off unless it antialiases itself; the scene wants it on.
    glEnable(GL_MULTISAMPLE);
    const auto background=lightBackground_ ? QColor(204,206,209) : EditorTheme::viewportBackground();glClearColor(float(background.redF()),float(background.greenF()),float(background.blueF()),1);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    if (!error_.isEmpty()) {
        painter.endNativePainting(); painter.setPen(Qt::white);
        painter.drawText(rect().adjusted(20,20,-20,-20), Qt::AlignCenter | Qt::TextWordWrap, error_);
        return;
    }
    const float dpr = float(devicePixelRatioF());
    const QVector2D size(float(width())*dpr, float(height())*dpr);
    glViewport(0, 0, int(size.x()), int(size.y()));
    const auto projection = projectionMatrix();
    const auto view = viewMatrix(), model = transform_.matrix();
    glDisable(GL_CULL_FACE); glDisable(GL_BLEND);
    glEnable(GL_DEPTH_TEST); glDepthMask(GL_TRUE);
    // The grid buffer ends with the two grid segments the X and Z axes cover (4 vertices) and
    // the three axes (6). Coloured axes are left out of orthographic views.
    const bool axes = axes_ && !camera_.orthographic;
    if ((grid_ || axes || frontMarker_) && !cleanCapture_) {
        gridShader_->bind(); gridShader_->setUniformValue("mvp", projection * view);
        // On the light background darker greys stand out: minor lines ~0.71, major ~0.58.
        gridShader_->setUniformValue("greyMap",lightBackground_ ? QVector2D(-1.6f,0.93f) : QVector2D(1,0));
        if (!grid_) {
            if (axes) {glBindVertexArray(gridVao_);glDrawArrays(GL_LINES,gridVertices_-6,6);}
        } else if (walking_) {
            // A treadmill: the capture stays and the floor slides back under its feet, by the
            // distance walked modulo the major-line period so the loop has no seam. A planted
            // foot then stays on the grid exactly when the speed is right. The axes stay put.
            const float slide = -float(std::fmod(walkDistance_, 5.0));
            const QColor floor = lightBackground_ ? QColor(204,206,209) : EditorTheme::viewportBackground();
            gridShader_->setUniformValue("offset", QVector3D(0,0,slide));
            gridShader_->setUniformValue("fade", QVector2D(10,15));
            gridShader_->setUniformValue("fadeColour", QVector3D(float(floor.redF()),float(floor.greenF()),float(floor.blueF())));
            glBindVertexArray(fineVao_); glDrawArrays(GL_LINES, 0, fineVertices_);
            // Whole grey lines, the segments under the axes included: those slide too.
            glBindVertexArray(gridVao_); glDrawArrays(GL_LINES, 0, gridVertices_-6);
            gridShader_->setUniformValue("offset", QVector3D());
            gridShader_->setUniformValue("fade", QVector2D());
            if (axes) {glDepthFunc(GL_LEQUAL);glDrawArrays(GL_LINES,gridVertices_-6,6);glDepthFunc(GL_LESS);}
        } else {
            glBindVertexArray(gridVao_); glDrawArrays(GL_LINES, 0, gridVertices_-10);
            if (!axes) {
                glDrawArrays(GL_LINES,gridVertices_-10,4);
            } else {
                // No grid segment runs beneath X/Z; equal depth also covers crossings.
                glDepthFunc(GL_LEQUAL);glDrawArrays(GL_LINES,gridVertices_-6,6);glDepthFunc(GL_LESS);
            }
        }
        if (frontMarker_) {glBindVertexArray(markerVao_);glDrawArrays(GL_TRIANGLES,0,markerVertices_);glDrawArrays(GL_LINES,markerVertices_,8);}
        gridShader_->setUniformValue("greyMap",QVector2D(1,0)); // crop and gizmo lines share this shader
        gridShader_->release();
    }
    // The viewer's frames are packed alone. The editor's carry their floats as well, and are
    // drawn packed only while playing (or, stopped, until the frame with its SH comes), as
    // Gaussians, outside the inspection sheet; else, or
    // where this context cannot draw them packed, their floats are drawn.
    const bool hybridFrame = frame_ && frame_->packed && !frame_->records.empty();
    const bool packedFrame = frame_ && frame_->packed && (!hybridFrame ||
        ((playbackPlaying_ || frame_->shOmitted) && splats_ && !sheetCapture_ && !frame_->shBlend.sources && splatPackedShader_ && packedFits(*frame_->packed->chunk)));
    lastPaintPacked_ = packedFrame;
    if (lighting_ && mesh_ && drawMesh_ && frame_) drawMesh(projection,view,model);
    if (!drawSplats_ && lighting_) {
        // The mesh alone.
    } else if (packedFrame && !hybridFrame && (!splatPackedShader_ || !splats_ || !packedFits(*frame_->packed->chunk))) {
        // Cannot be drawn here: the owner switches to floats and asks again.
        if (!packedFailureReported_) {packedFailureReported_=true;QMetaObject::invokeMethod(this,[this] {emit packedRenderingFailed();},Qt::QueuedConnection);}
    } else if (frame_ && (packedFrame || !frame_->points.empty())) {
        QElapsedTimer timer;
        timer.start();
        GLint maxTexels = 0; glGetIntegerv(GL_MAX_TEXTURE_BUFFER_SIZE, &maxTexels);
        const bool splats = packedFrame || (splats_ && frame_->points.size()*4 <= size_t(maxTexels));
        const auto &blend=frame_->shBlend;const bool blendSh=bool(blend.sources);
        // A packed frame's buffers are its chunk's. An editor frame keeps its floats to upload
        // should it be drawn that way later; one drawn that way ends the packed sequence, so
        // the next packed frame is sorted at once rather than after an old one.
        if (packedFrame && !hybridFrame) frameDirty_=splatsDirty_=false;
        if (!packedFrame && drawnPacked_) {drawnPacked_.reset();drawnPackedSerial_=0;packedRequests_.clear();}
        if (frameDirty_ && !splats && !packedFrame) {
            glBindBuffer(GL_ARRAY_BUFFER, buffer_);
            glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(frame_->points.size()*sizeof(PointVertex)), frame_->points.data(), GL_STREAM_DRAW);
        }
        if (frameDirty_ && !packedFrame) {
            shCoefficients_ = frame_->coefficients;
            GLint maxTexels = 0; glGetIntegerv(GL_MAX_TEXTURE_BUFFER_SIZE, &maxTexels);
            const auto &sh=blendSh ? blend.sources->values : frame_->sh;
            if (sh.size()/3 > size_t(maxTexels) || (blendSh && frame_->total>size_t(maxTexels))) {
                shCoefficients_ = 0;
                emit renderFailed(tr("This GPU cannot hold all SH coefficients for this capture; showing base color."));
            }
            if (!blendSh || uploadedBlendSources_.lock()!=blend.sources) {
                glBindBuffer(GL_TEXTURE_BUFFER, blendSh ? blendSourceBuffer_ : shBuffer_);
                const float dummy[3] = {};
                const auto shBytes=shCoefficients_ ? GLsizeiptr(sh.size()*sizeof(float)) : GLsizeiptr(sizeof(dummy));
                const auto *shData=shCoefficients_ ? sh.data() : dummy;
                // Orphan first so the previous draw keeps its own storage. Mapping the
                // replacement avoids a second driver-side copy of the large SH array.
                glBufferData(GL_TEXTURE_BUFFER,shBytes,nullptr,GL_STREAM_DRAW);
                bool uploaded=false;
                if (auto *mapped=glMapBufferRange(GL_TEXTURE_BUFFER,0,shBytes,GL_MAP_WRITE_BIT|GL_MAP_UNSYNCHRONIZED_BIT)) {
                    std::memcpy(mapped,shData,size_t(shBytes));uploaded=glUnmapBuffer(GL_TEXTURE_BUFFER);
                }
                if (!uploaded) glBufferData(GL_TEXTURE_BUFFER,shBytes,shData,GL_STREAM_DRAW);
                glBindTexture(GL_TEXTURE_BUFFER,blendSh ? blendSourceTexture_ : shTexture_);glTexBuffer(GL_TEXTURE_BUFFER,GL_RGB32F,blendSh ? blendSourceBuffer_ : shBuffer_);
                if (blendSh) uploadedBlendSources_=blend.sources;
            }
            if (blendSh && shCoefficients_) {
                blendIndexUpload_.resize(size_t(frame_->total)*2);
                for (size_t i=0;i<size_t(frame_->total);++i) {blendIndexUpload_[i*2]=(*blend.source)[i];blendIndexUpload_[i*2+1]=(*blend.partner)[i];}
                glBindBuffer(GL_TEXTURE_BUFFER,blendIndexBuffer_);glBufferData(GL_TEXTURE_BUFFER,GLsizeiptr(blendIndexUpload_.size()*sizeof(uint32_t)),blendIndexUpload_.data(),GL_STREAM_DRAW);
                glActiveTexture(GL_TEXTURE3);glBindTexture(GL_TEXTURE_BUFFER,blendIndexTexture_);glTexBuffer(GL_TEXTURE_BUFFER,GL_RG32UI,blendIndexBuffer_);glActiveTexture(GL_TEXTURE0);
            }
            if (lighting_) {
                // One normal per record, read by its source id; a dummy when there are none.
                const float none[3]={};const bool has=!frame_->normals.empty();
                glBindBuffer(GL_TEXTURE_BUFFER,normalBuffer_);
                glBufferData(GL_TEXTURE_BUFFER,has ? GLsizeiptr(frame_->normals.size()*sizeof(float)) : GLsizeiptr(sizeof(none)),has ? frame_->normals.data() : none,GL_STREAM_DRAW);
                glBindTexture(GL_TEXTURE_BUFFER,normalTexture_);glTexBuffer(GL_TEXTURE_BUFFER,GL_RGB32F,normalBuffer_);
                uploadedPackedNormals_.reset();
            }
            frameDirty_ = false;
            uploadMs_ = timer.nsecsElapsed()/1e6;
            frameTimings_.upload=uploadMs_;
        }
        if (splats_ && !splats && !splatLimitReported_) {
            splatLimitReported_ = true;
            emit renderFailed(tr("This GPU cannot hold this many splats; showing points."));
        }
        if (splats && splatsDirty_ && !packedFrame) {
            timer.restart();
            // Four texels per record: position+opacity, rotation, scale+source, colour+visibility.
            auto &data=splatUpload_;data.resize(frame_->points.size()*16);
            for (size_t i=0; i<frame_->points.size(); ++i) {
                // A point without its record (never from a capture) shows as a small opaque sphere.
                static const Splat fallback{{0,0,0},{0,0,0,1},{0.005f,0.005f,0.005f},{0,0,0,1},0};
                const auto &p = frame_->points[i];
                const auto &r = size_t(p.id)<frame_->records.size() ? frame_->records[size_t(p.id)] : fallback;
                float *d = data.data()+i*16;
                d[0]=p.position[0]; d[1]=p.position[1]; d[2]=p.position[2]; d[3]=r.color[3];
                std::copy_n(r.rotation,4,d+4);
                d[8]=r.scale[0]; d[9]=r.scale[1]; d[10]=r.scale[2]; d[11]=p.id;
                d[12]=p.color[0]; d[13]=p.color[1]; d[14]=p.color[2]; d[15]=p.modifierVisibility;
            }
            glBindBuffer(GL_TEXTURE_BUFFER, splatBuffer_);
            frameTimings_.pack=timer.nsecsElapsed()/1e6;timer.restart();
            glBufferData(GL_TEXTURE_BUFFER, GLsizeiptr(data.size()*sizeof(float)), data.data(), GL_STREAM_DRAW);
            glBindTexture(GL_TEXTURE_BUFFER, splatTexture_); glTexBuffer(GL_TEXTURE_BUFFER, GL_RGBA32F, splatBuffer_);
            splatsDirty_ = false;
            frameTimings_.upload+=timer.nsecsElapsed()/1e6;
        }
        glEnable(GL_DEPTH_TEST); glDepthMask(GL_TRUE);
        glDisable(GL_BLEND); glEnable(GL_PROGRAM_POINT_SIZE);
        auto *shader = packedFrame ? splatPackedShader_.get() : splats ? splatPrepareShader_.get() : pointShader_.get();
        shader->bind();
        // A packed frame: the one whose order is ready, which may still be the previous one.
        const PackedFrame *drawn = packedFrame ? preparePacked(shader, view*model) : nullptr;
        // Packed splats are in the capture's own space; its motion is part of the model.
        const QMatrix4x4 recordModel = drawn ? model*QMatrix4x4(drawn->motion).transposed() : model;
        shader->setUniformValue("model", recordModel); shader->setUniformValue("view", view);
        shader->setUniformValue("projection", projection);
        shader->setUniformValue("pointSize", pointSize_*dpr);
        auto activeModifiers=modifiers_;
        if (!modifierStack_) {Modifier modifier;modifier.crop=crop_;activeModifiers={modifier};}
        if (!compiledModifiers_ || !modifierStack_) compiledModifiers_=std::make_unique<CompiledModifiers>(activeModifiers);
        const auto &modifiers=*compiledModifiers_;std::vector<QVector4D> values;
        shader->setUniformValue("usePurgeMask",frame_->greensApplied || !modifiers.isolations.isEmpty() || !modifiers.prunes.isEmpty() || !modifiers.erased.empty());
        shader->setUniformValue("colourMatrix",QMatrix3x3(modifiers.colour.data()));
        if (splats) shader->setUniformValue("opacityScale",modifiers.opacity);
        for (const auto &crop:modifiers.crops) {
            for (int col=0;col<4;++col) values.push_back(crop.inverse.column(col));
            values.push_back({float(int(crop.volume.shape)),crop.volume.height,crop.volume.radius,crop.volume.remove ? 1.f : 0.f});
            values.push_back({crop.volume.width*.5f,crop.volume.depth*.5f,crop.volume.radiusZ,0});
        }
        // The worker has already decided Remove green when the colours shown are despilled.
        if (!frame_->greensApplied) for (const auto &green:modifiers.greens) values.push_back({green.minimumSaturation,green.hueTolerance,green.afterColour ? 1.f : 0.f,green.linearRgb ? 1.f : 0.f});
        GLint maximum=0;glGetIntegerv(GL_MAX_TEXTURE_BUFFER_SIZE,&maximum);size_t drawCount=frame_->points.size();
        const bool cpuFiltering=values.size()>size_t(maximum);
        std::vector<uint8_t> cpuKeep;
        if (cpuFiltering && splats) {
            // Splats filter while sorting: the records stay, the draw order leaves them out.
            cpuKeep.resize(frame_->points.size());
            for (size_t i=0; i<cpuKeep.size(); ++i) {const auto &p=frame_->points[i];
                cpuKeep[i] = keepsPreviewPoint(p,model,modifiers,frame_->greensApplied,cropEditing_ && crop_.showRemovedInRed);}
            values.clear();
        } else if (cpuFiltering) {
            std::vector<PointVertex> points;points.reserve(frame_->points.size());
            for (const auto &p:frame_->points) if (keepsPreviewPoint(p,model,modifiers,frame_->greensApplied,cropEditing_ && crop_.showRemovedInRed)) points.push_back(p);
            glBindBuffer(GL_ARRAY_BUFFER,buffer_);glBufferData(GL_ARRAY_BUFFER,GLsizeiptr(points.size()*sizeof(PointVertex)),points.data(),GL_STREAM_DRAW);drawCount=points.size();values.clear();
        }
        cpuFiltered_=cpuFiltering;
        if (values.empty()) values.push_back({0,0,0,0});
        glBindBuffer(GL_TEXTURE_BUFFER,modifierBuffer_);glBufferData(GL_TEXTURE_BUFFER,GLsizeiptr(values.size()*sizeof(QVector4D)),values.data(),GL_STREAM_DRAW);
        glActiveTexture(GL_TEXTURE1);glBindTexture(GL_TEXTURE_BUFFER,modifierTexture_);glTexBuffer(GL_TEXTURE_BUFFER,GL_RGBA32F,modifierBuffer_);
        shader->setUniformValue("modifierData",1);shader->setUniformValue("cropCount",cpuFiltering ? 0 : int(modifiers.crops.size()));shader->setUniformValue("greenCount",cpuFiltering || frame_->greensApplied ? 0 : int(modifiers.greens.size()));shader->setUniformValue("editingCrop",cropEditing_ && !cleanCapture_ && !sheetCapture_);shader->setUniformValue("editShowsRed",crop_.showRemovedInRed);
        shader->setUniformValue("showRemoved",sheetCapture_ && sheetShowRemoved_);
        const auto eye = view.inverted().map(QVector3D(0,0,0));
        shader->setUniformValue("eyeLocal", recordModel.inverted().map(eye));
        shader->setUniformValue("shCoefficients", drawn ? drawn->chunk->coefficients : shCoefficients_);
        shader->setUniformValue("shEvaluated", splats && splatShDegree_>=0 ? splatShDegree_*(splatShDegree_+2) : 15);
        shader->setUniformValue("shData", 0);
        shader->setUniformValue("blendSh",blendSh);shader->setUniformValue("blendIndices",3);
        shader->setUniformValue("blendEndCount",blendSh ? int(blend.sources->endCount) : 0);shader->setUniformValue("blendFraction",blend.fraction);
        glActiveTexture(GL_TEXTURE3);glBindTexture(GL_TEXTURE_BUFFER,blendIndexTexture_);
        if (lighting_) {
            const auto normals=drawn ? drawn->localNormals : std::shared_ptr<const std::vector<float>>();
            const int normalUnit=packedFrame ? 18 : 4;
            if (normals && uploadedPackedNormals_.lock()!=normals) {
                glBindBuffer(GL_TEXTURE_BUFFER,normalBuffer_);glBufferData(GL_TEXTURE_BUFFER,GLsizeiptr(normals->size()*sizeof(float)),normals->data(),GL_STREAM_DRAW);
                glActiveTexture(GL_TEXTURE18);glBindTexture(GL_TEXTURE_BUFFER,normalTexture_);glTexBuffer(GL_TEXTURE_BUFFER,GL_RGB32F,normalBuffer_);uploadedPackedNormals_=normals;
            }
            updateSelfShadows(model,modifiers,packedFrame ? drawnPacked_.get() : frame_.get(),packedFrame);
            setLightUniforms(shader,recordModel,packedFrame,drawn ? QMatrix4x4(drawn->motion).transposed() : QMatrix4x4());
            shader->setUniformValue("normalData",normalUnit);shader->setUniformValue("hasNormals",packedFrame ? bool(normals) : !frame_->normals.empty());
            glActiveTexture(GLenum(GL_TEXTURE0+normalUnit));glBindTexture(GL_TEXTURE_BUFFER,normalTexture_);
        }
        glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_BUFFER,blendSh ? blendSourceTexture_ : shTexture_);
        if (splats) {
            timer.restart();
            const auto modelView = view*model;
            auto depthAxisMoved = [&](const QMatrix4x4 &from) {
                for (int c=0; c<4; ++c) if (std::abs(modelView(2,c)-from(2,c))>1e-5f*(c==3 ? std::max(1.f,std::abs(modelView(2,3))) : 1.f)) return true;
                return false; };
            auto upload = [&] {
                glBindBuffer(GL_ARRAY_BUFFER, orderBuffer_);
                glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(splatOrder_.size()*sizeof(uint32_t)), splatOrder_.data(), GL_STREAM_DRAW); };
            if (packedFrame) {
                // preparePacked has the order in place.
            } else if (cpuFiltering || sheetCapture_) {
                // That order leaves the filtered splats out, so it is made here, for this paint;
                // an inspection view's camera is used once, so it is sorted here too.
                sortBackToFront(frame_->points, modelView, cpuFiltering ? &cpuKeep : nullptr, splatDepths_, splatOrder_); upload();
                sortedSerial_ = frameSerial_; sortedView_ = modelView; orderComplete_ = false;
            } else {
                SplatSorter::Result result;
                if (sorter_->take(result) && result.serial==frameSerial_) {
                    splatOrder_ = std::move(result.order); upload();
                    sortedSerial_ = frameSerial_; sortedView_ = result.modelView; orderComplete_ = true;
                }
                // Even when two frames have the same number of splats, their active points and
                // depths can differ. Never draw a new frame with the previous frame's order.
                if (sortedSerial_!=frameSerial_) {
                    sortBackToFront(frame_->points, modelView, nullptr, splatDepths_, splatOrder_); upload();
                    sortedSerial_ = frameSerial_; sortedView_ = modelView; orderComplete_ = true;
                }
                if ((sortedSerial_!=frameSerial_ || depthAxisMoved(sortedView_)) &&
                    (requestedSerial_!=frameSerial_ || depthAxisMoved(requestedView_))) {
                    sorter_->request(frame_, frameSerial_, modelView);
                    requestedSerial_ = frameSerial_; requestedView_ = modelView;
                }
            }
            frameTimings_.sort=timer.nsecsElapsed()/1e6;
            glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_BUFFER, splatTexture_);
            shader->setUniformValue("splatData", 2);
            shader->setUniformValue("viewportPixels", size);
            shader->setUniformValue("orthographic", camera_.orthographic && camera_.preset!=ViewPreset::Free);
            // A baked capture is plain 3DGS: it is no longer drawn with the compensation.
            // A mutable Qt iterator would detach the shared stack on every
            // paint and make setModifiers invalidate shadows on the next tick.
            double bake=0;for (const auto &m:std::as_const(modifiers_)) if (m.active() && m.type==ModifierType::BakeAntialiasing) bake=std::max(bake,m.bakeSize());
            const float modelScale=float(std::cbrt(std::abs(double(model.determinant())))); // affine: the 3x3 block's
            shader->setUniformValue("antialiased", splatAntialiasing_ && bake<=0);
            shader->setUniformValue("bakeSize", float(bake)/std::max(modelScale,1e-6f));
            const bool measureGpu=qEnvironmentVariableIsSet("PLAYBACK_GPU_TIMING");GLuint queries[2]={};
            if (measureGpu) {glGenQueries(2,queries);glBeginQuery(GL_TIME_ELAPSED,queries[0]);}
            const size_t prepared = drawn ? size_t(drawn->chunk->splats) : frame_->points.size();
            const bool spatial=lighting_ && selfShadows_ && lit() && selfIllumination_<1.f &&
                selfShadowMaskValid_ && shadowPrimitiveUpload_.size()==prepared*16;
            if (lighting_) shader->setUniformValue("spatialOrder",spatial);
            glBindBuffer(GL_TRANSFORM_FEEDBACK_BUFFER,projectedBuffer_);
            glBufferData(GL_TRANSFORM_FEEDBACK_BUFFER,GLsizeiptr(std::max<size_t>(1,prepared)*12*sizeof(float)),nullptr,GL_STREAM_DRAW);
            glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER,0,projectedBuffer_);
            glBindVertexArray(splatPrepareVao_);glEnable(GL_RASTERIZER_DISCARD);
            glBeginTransformFeedback(GL_POINTS);glDrawArrays(GL_POINTS,0,GLsizei(prepared));glEndTransformFeedback();
            glDisable(GL_RASTERIZER_DISCARD);glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER,0,0);
            if (measureGpu) glEndQuery(GL_TIME_ELAPSED);
            shader->release();splatShader_->bind();
            glBindTexture(GL_TEXTURE_BUFFER,projectedTexture_);glTexBuffer(GL_TEXTURE_BUFFER,GL_RGBA32F,projectedBuffer_);
            splatShader_->setUniformValue("projectedData",2);
            splatShader_->setUniformValue("spatialOrder",spatial);
            splatShader_->setUniformValue("shadowOrder",spatial ? (packedFrame ? 20 : 6) : 2);
            // Premultiplied, back to front; tested against the floor but leaving no depth behind.
            glEnable(GL_BLEND); glBlendFuncSeparate(GL_ONE, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
            glDepthMask(GL_FALSE);
            if (measureGpu) glBeginQuery(GL_TIME_ELAPSED,queries[1]);
            glBindVertexArray(splatVao_); glDrawArraysInstanced(GL_TRIANGLE_STRIP, 0, 4, GLsizei(splatOrder_.size()));
            if (measureGpu) {
                glEndQuery(GL_TIME_ELAPSED);GLuint64 ns=0;glGetQueryObjectui64v(queries[0],GL_QUERY_RESULT,&ns);frameTimings_.gpuPrepare=double(ns)/1e6;
                glGetQueryObjectui64v(queries[1],GL_QUERY_RESULT,&ns);frameTimings_.gpuDraw=double(ns)/1e6;glDeleteQueries(2,queries);
            }
            splatShader_->release();
            glActiveTexture(GL_TEXTURE0);
        } else {
            glBindVertexArray(vao_); glDrawArrays(GL_POINTS, 0, GLsizei(drawCount));
        }
        shader->release(); glDisable(GL_BLEND); glDepthMask(GL_TRUE);
    }
    if (!cleanCapture_ && !sheetCapture_) {
        drawGhost(projection*view,QSize(int(size.x()),int(size.y())),dpr);
        drawCrop(projection*view); drawGizmo(projection*view);
    }
    if (sheetCapture_ && sheetCrop_) drawCrop(projection*view,true);
    glBindVertexArray(0);
    glDisable(GL_DEPTH_TEST); glDisable(GL_PROGRAM_POINT_SIZE);
    painter.endNativePainting();
    if (cleanCapture_ || sheetCapture_) return;
    if (lighting_ && frame_) drawLightIcons(painter);
    if (!viewMarkers_.isEmpty()) {
        updateMarkerOcclusion(model,view,projection*view);
        painter.setRenderHint(QPainter::Antialiasing);QFont font("Segoe UI",8);font.setBold(true);painter.setFont(font);
        const QColor violet(139,92,246);
        for (int i=0;i<viewMarkers_.size();++i) {
            const auto &marker=viewMarkers_[i];QPointF at;if (!projectPoint(marker.world,&at)) continue;
            const QRectF disc(at.x()-9,at.y()-9,18,18);
            if (marker.suggested) {
                // A target: where the next marker probably goes. Enter takes it.
                painter.setOpacity(1);painter.setBrush(Qt::NoBrush);
                for (const auto &pen:{QPen(QColor(0,0,0,150),4),QPen(QColor(255,214,10),2)}) {
                    painter.setPen(pen);painter.drawEllipse(at,13,13);
                    painter.drawLine(QPointF(at.x()-19,at.y()),QPointF(at.x()-7,at.y()));painter.drawLine(QPointF(at.x()+7,at.y()),QPointF(at.x()+19,at.y()));
                    painter.drawLine(QPointF(at.x(),at.y()-19),QPointF(at.x(),at.y()-7));painter.drawLine(QPointF(at.x(),at.y()+7),QPointF(at.x(),at.y()+19));
                }
                painter.setPen(QColor(255,214,10));painter.drawText(QRectF(at.x()+14,at.y()-24,60,16),Qt::AlignLeft|Qt::AlignVCenter,QString::number(marker.number)+QStringLiteral("?"));
                continue;
            }
            // Behind splats: still there, but faint and with a broken ring, so it is not placed
            // twice - and not to be clicked through the subject.
            const bool hidden=i<int(markerHidden_.size()) && markerHidden_[size_t(i)];painter.setOpacity(hidden ? .2 : 1);
            QPen ring(marker.selected ? Qt::white : QColor(20,20,24),marker.selected ? 2.0 : 1.0);if (hidden) {ring=QPen(Qt::white,1.5);ring.setStyle(Qt::DashLine);}
            painter.setPen(ring);painter.setBrush(marker.paired ? violet : QColor(30,30,36,200));painter.drawEllipse(disc);
            if (!marker.paired) {painter.setPen(QPen(violet,2));painter.setBrush(Qt::NoBrush);painter.drawEllipse(disc.adjusted(2,2,-2,-2));}
            painter.setPen(Qt::white);painter.drawText(disc,Qt::AlignCenter,QString::number(marker.number));
        }
        painter.setOpacity(1);
    }
    if (!busyText_.isEmpty()) {
        // The whole view dimmed while it works, the message in its middle.
        painter.fillRect(rect(),QColor(0,0,0,190));
        // In the font the empty view asks for a capture in.
        painter.setFont(QFont("Segoe UI",18));painter.setPen(Qt::white);painter.drawText(rect(),Qt::AlignCenter,busyText_);
    }
    if (pointPicking_ && selectTool_==SelectTool::None) {
        painter.setPen(overlayText()); painter.setFont(QFont("Segoe UI", 9));
        painter.drawText(18, height()-18, pickHint_.isEmpty() ? tr("Click: place a marker   ·   Drag: orbit   ·   Right drag: pan   ·   Esc: stop") : pickHint_);
    } else if (selectTool_ != SelectTool::None) {
        painter.setRenderHint(QPainter::Antialiasing);
        // Pink picks; its inverse, green, while Alt is held or the stroke subtracts.
        const bool subtracting = selecting_ ? strokeMode_==SelectMode::Subtract : (QGuiApplication::queryKeyboardModifiers() & Qt::AltModifier);
        const QColor ink = subtracting ? QColor(0,204,64) : QColor(255,51,191);
        if (selecting_ && selectTool_==SelectTool::Brush) { QColor fill=ink; fill.setAlpha(60); painter.fillPath(brushRegion(stroke_,brushRadius_),fill); }
        if (selecting_ && selectTool_==SelectTool::Lasso) { QColor fill=ink; fill.setAlpha(40); QPainterPath closed=stroke_; closed.closeSubpath(); painter.fillPath(closed,fill); painter.setPen(QPen(ink,1.5)); painter.drawPath(stroke_); }
        if (selectTool_==SelectTool::Brush) { painter.setPen(QPen(ink,1.5)); painter.setBrush(Qt::NoBrush); painter.drawEllipse(hover_,brushRadius_,brushRadius_); }
        if (selectTool_==SelectTool::Paint) drawPaintBrush(painter);
        else {
            painter.setPen(overlayText()); painter.setFont(QFont("Segoe UI", 9));
            painter.drawText(18, height()-18, tr("Drag: pick (add)   ·   Ctrl: replace   ·   Alt: subtract   ·   Right drag: orbit   ·   Middle drag: pan"));
        }
    } else if (viewerMode_) {
    painter.setPen(overlayText()); painter.setFont(QFont("Segoe UI", 9));
    painter.drawText(18, height()-18, tr("Drag: orbit   ·   Right drag: pan   ·   Wheel: zoom   ·   Double-click: focus"));
    } else {
    painter.setPen(overlayText()); painter.setFont(QFont("Segoe UI", 9));
    painter.drawText(18, height()-18, mode_ == TransformMode::None
        ? tr("Drag: orbit   ·   Right drag: pan   ·   Wheel: zoom   ·   G/R/S: transform")
        : tr("Drag a gizmo handle to transform   ·   Repeat G/R/S: Global/Local   ·   Esc: exit mode"));
    }
    if (!infoText_.isEmpty() && frame_) {
        painter.setPen(overlayText()); painter.setFont(QFont("Segoe UI", 9));
        painter.drawText(18, height()-38, infoText_);
    }
    updateStatistics();
    if (!frame_) {
        painter.setPen(lightBackground_ ? QColor("#333") : QColor("#ddd")); painter.setFont(QFont("Segoe UI", 18));
        painter.drawText(rect().adjusted(30,30,-30,-30), Qt::AlignCenter,
                         !emptyHint_.isEmpty() ? emptyHint_
                         : viewerMode_ ? tr("Open or drop a .vgs or .pgs capture\n\nCtrl+O")
                                     : tr("Import a .vgs or .mint capture\n\nCtrl+I"));
    }
}
void Viewport::setFrame(FramePtr frame) {
    ++frameRevision_;
    if (!frame) setGhost(false);
    if (!frame) setTransformMode(TransformMode::None);
    frame_ = std::move(frame); ++frameSerial_; frameDirty_ = true; splatsDirty_ = true;
    if (!frame_ || !frame_->packed) {drawnPacked_.reset();drawnPackedSerial_=0;packedRequests_.clear();packedFailureReported_=false;pickPoints_.clear();}
    update();
}
bool Viewport::packedFits(const PackedChunk &c) const {
    GLint texels=0,units=0;
    auto *gl=const_cast<Viewport *>(this);
    gl->glGetIntegerv(GL_MAX_TEXTURE_BUFFER_SIZE,&texels);gl->glGetIntegerv(GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS,&units);
    const size_t largest=std::max({size_t(c.splats),c.positionSamples.size()/2,c.positionTerms.size()/2,c.rotationTerms.size(),
        c.rotationSamples.size(),c.shStatic.size(),c.books.size()/4,size_t(basisLayout(c).total)});
    return units>=(lighting_ ? 21 : 18) && largest<=size_t(texels) && c.splats<uint64_t(std::numeric_limits<int>::max());
}
const PackedFrame *Viewport::preparePacked(QOpenGLShaderProgram *shader,const QMatrix4x4 &modelView) {
    auto depthAxisMoved=[&](const QMatrix4x4 &from) {
        for (int c=0;c<4;++c) if (std::abs(modelView(2,c)-from(2,c))>1e-5f*(c==3 ? std::max(1.f,std::abs(modelView(2,3))) : 1.f)) return true;
        return false;};
    auto uploadOrder=[&] {glBindBuffer(GL_ARRAY_BUFFER,orderBuffer_);glBufferData(GL_ARRAY_BUFFER,GLsizeiptr(splatOrder_.size()*sizeof(uint32_t)),splatOrder_.data(),GL_STREAM_DRAW);};
    QElapsedTimer timer;timer.start();
    SplatSorter::Result result;
    if (sorter_->take(result)) {
        // A frame's order: it and its geometry go on screen together. The drawn frame's own
        // (the view moved), or any newer frame's, even if a newer one still is on its way.
        if (drawnPacked_ && result.serial==drawnPackedSerial_) {splatOrder_=std::move(result.order);uploadOrder();sortedView_=result.modelView;}
        else if (result.serial>drawnPackedSerial_)
            for (const auto &[serial,frame]:packedRequests_) if (serial==result.serial) {
                splatOrder_=std::move(result.order);uploadOrder();drawnPacked_=frame;drawnPackedSerial_=serial;sortedView_=result.modelView;break;
            }
        while (!packedRequests_.empty() && packedRequests_.front().first<=drawnPackedSerial_) packedRequests_.pop_front();
    }
    // When tracing shadows an extra paint of the previous frame is much more
    // expensive than sorting the new one here. Keep asynchronous camera sorts.
    const bool traceShadows=selfShadows_ && lit() && selfIllumination_<1.f && !frame_->records.empty();
    if (!drawnPacked_ || (traceShadows && drawnPackedSerial_!=frameSerial_)) {
        sortBackToFront(*frame_,modelView,splatDepths_,splatOrder_);uploadOrder();
        drawnPacked_=frame_;drawnPackedSerial_=frameSerial_;sortedView_=modelView;packedRequests_.clear();
    }
    sortedSerial_=drawnPackedSerial_;orderComplete_=true;
    if ((drawnPackedSerial_!=frameSerial_ || depthAxisMoved(sortedView_)) && (requestedSerial_!=frameSerial_ || depthAxisMoved(requestedView_))) {
        sorter_->request(frame_,frameSerial_,modelView);requestedSerial_=frameSerial_;requestedView_=modelView;
        if (drawnPackedSerial_!=frameSerial_ && (packedRequests_.empty() || packedRequests_.back().first!=frameSerial_)) {
            packedRequests_.emplace_back(frameSerial_,frame_);
            if (packedRequests_.size()>3) packedRequests_.pop_front();
        }
    }
    frameTimings_.sort=timer.nsecsElapsed()/1e6;timer.restart();

    const auto &packed=drawnPacked_->packed;const PackedChunk &c=*packed->chunk;
    auto buffer=[&](int slot,GLenum format,const void *data,size_t bytes) {
        glBindBuffer(GL_TEXTURE_BUFFER,packedBuffers_[size_t(slot)]);glBufferData(GL_TEXTURE_BUFFER,GLsizeiptr(bytes),data,GL_STATIC_DRAW);
        glBindTexture(GL_TEXTURE_BUFFER,packedTextures_[size_t(slot)]);glTexBuffer(GL_TEXTURE_BUFFER,format,packedBuffers_[size_t(slot)]);};
    auto words=[&](int slot,GLenum format,const std::vector<uint32_t> &v) {buffer(slot,format,v.data(),v.size()*4);};
    glActiveTexture(GL_TEXTURE4);
    if (uploadedPackedChunk_.lock()!=packed->chunk) {
        // Once per chunk: everything per splat and the codebooks.
        words(0,GL_RGBA32UI,c.splatA);words(1,GL_RGBA32UI,c.splatB);words(2,GL_RGBA32UI,c.splatC);
        words(3,GL_RG32UI,c.positionSamples);words(4,GL_R32UI,c.rotationSamples);
        words(5,GL_RG32UI,c.positionTerms);words(6,GL_R32UI,c.rotationTerms);
        words(7,GL_R32UI,c.shStatic);words(8,GL_R32UI,c.shTemporal);
        buffer(9,GL_RGBA32F,c.books.data(),c.books.size()*4);buffer(11,GL_RG32F,c.luts.data(),c.luts.size()*4);
        uploadedPackedChunk_=packed->chunk;
    }
    // Once per frame: the shared tables at its instant, a few hundred kilobytes.
    if (uploadedPackedBasis_.lock()!=packed) {buffer(10,GL_RGBA32F,packed->basis.data(),packed->basis.size()*4);uploadedPackedBasis_=packed;}
    // The editor's per frame, or a texel standing in for them.
    if (uploadedPackedExtras_.lock()!=packed) {
        static const uint8_t noVisibility[1]={};static const uint16_t noColour[4]={};
        if (packed->visibility.empty()) buffer(12,GL_R8UI,noVisibility,sizeof noVisibility);else buffer(12,GL_R8UI,packed->visibility.data(),packed->visibility.size());
        if (packed->colours.empty()) buffer(13,GL_RGBA16F,noColour,sizeof noColour);else buffer(13,GL_RGBA16F,packed->colours.data(),packed->colours.size()*sizeof(uint16_t));
        uploadedPackedExtras_=packed;
    }
    for (int i=0;i<14;++i) {glActiveTexture(GLenum(GL_TEXTURE4+i));glBindTexture(GL_TEXTURE_BUFFER,packedTextures_[size_t(i)]);}
    glActiveTexture(GL_TEXTURE0);
    frameTimings_.upload+=timer.nsecsElapsed()/1e6;uploadMs_=frameTimings_.upload; // what the overlay reports

    const auto layout=basisLayout(c);
    shader->setUniformValue("vgsFrame",int(packed->instant.frame));shader->setUniformValue("vgsSamples",int(c.samples));
    shader->setUniformValue("vgsGroupCount",c.groupCount);shader->setUniformValue("vgsSplats",int(c.splats));
    shader->setUniformValue("vgsSh0Stride",int(c.sh0Stride));shader->setUniformValue("vgsOpaStride",int(c.opacityStride));
    shader->setUniformValue("vgsEntriesStatic",int(c.entriesStatic));shader->setUniformValue("vgsEntriesTemporal",int(c.entriesTemporal));
    shader->setUniformValue("vgsBooksTemporal",int(uint64_t(c.planes)*3*c.entriesStatic));shader->setUniformValue("vgsShPlanes",c.planes);
    glUniform4i(shader->uniformLocation("vgsBasisOffset"),layout.position,layout.sh0,layout.opacity,layout.rotation);
    shader->setUniformValue("vgsAlpha",packed->instant.alpha);shader->setUniformValue("vgsNormalized",packed->instant.normalized);
    shader->setUniformValue("vgsHasVisibility",int(!packed->visibility.empty()));shader->setUniformValue("vgsHasColours",int(!packed->colours.empty()));
    shader->setUniformValue("vgsShMatrix",QMatrix3x3(packed->shMatrix));
    shader->setUniformValueArray("vgsGroupA",c.groupA,PackedChunk::MaxGroups,4);shader->setUniformValueArray("vgsGroupB",c.groupB,PackedChunk::MaxGroups,4);
    return packed.get();
}
const std::vector<PointVertex> &Viewport::pickablePoints() const {
    static const std::vector<PointVertex> none;
    if (!frame_) return none;
    // The editor's frames carry their floats too.
    if (!frame_->packed || !frame_->records.empty()) return frame_->points;
    if (pickPointsSerial_!=frameSerial_) {
        const auto &p=*frame_->packed;pickPoints_.clear();
        for (size_t i=0;i<p.alive.size();++i) if (p.alive[i]) {
            PointVertex v{};std::copy_n(p.positions.data()+i*3,3,v.position);v.id=float(i);pickPoints_.push_back(v);
        }
        pickPointsSerial_=frameSerial_;
    }
    return pickPoints_;
}
void Viewport::setPlaybackRate(bool playing,double targetFps) {
    if (playbackPlaying_ != playing || (playing && std::abs(targetPlaybackFps_-targetFps)>1e-6)) {
        presentedFrames_=playbackFrames_=0;playbackFps_=0;
        presentedFrameSerial_=frameSerial_;
        performanceSampleIndex_=performanceSampleCount_=0;
        viewportIdle_=!playing;
        performanceClock_.restart();performanceTimer_.start();
    }
    playbackPlaying_=playing;targetPlaybackFps_=targetFps;
    updateStatistics();
}
void Viewport::updateStatistics() {
    if (viewerMode_) {statistics_->hide();return;}
    statistics_->setVisible(bool(frame_));
    if (!frame_) {statistics_->clear();return;}
    QString text=tr("%1 source points   ·   %2 visible\nDecode %3 ms   ·   upload %4 ms   ·   %5")
        .arg(qulonglong(frame_->points.size())).arg(qulonglong(visibleSplats())).arg(frame_->decodeMs,0,'f',1).arg(uploadMs_,0,'f',1).arg(shCoefficients_ ? "SH" : "base color");
    if (!playbackTimeText_.isEmpty()) text+='\n'+playbackTimeText_;
    const QScreen *screen=window()->windowHandle() ? window()->windowHandle()->screen() : QGuiApplication::primaryScreen();
    const QString viewport=viewportIdle_ ? tr("Viewport idle")
        : performanceSampleCount_==0 ? tr("Viewport measuring…")
        : screen ? tr("Viewport %1 FPS / display %2 Hz (VSync)").arg(viewportFps_,0,'f',1).arg(screen->refreshRate(),0,'f',1)
                 : tr("Viewport %1 FPS (VSync)").arg(viewportFps_,0,'f',1);
    const QString playback=playbackPlaying_ && performanceSampleCount_==0 ? tr("measuring…")
        : tr("%1 FPS").arg(playbackFps_,0,'f',1);
    text+=tr("\nPlayback %1 / target %2 FPS\n%3")
        .arg(playback).arg(targetPlaybackFps_,0,'f',1).arg(viewport);
    if (statistics_->text()!=text) {statistics_->setText(text);statistics_->adjustSize();}
}
size_t Viewport::visibleSplats() {
    if (!frame_) return 0;
    if (!visibleSplatsDirty_ && visibleSplatsSerial_==frameSerial_) return visibleSplats_;
    if (!visibleSplatsDirty_ && playbackPlaying_ && visibleSplatsClock_.isValid() && visibleSplatsClock_.elapsed()<500) return visibleSplats_;
    size_t count=0;
    if (frame_->points.empty() && frame_->packed) count=size_t(std::count(frame_->packed->alive.begin(),frame_->packed->alive.end(),uint8_t(1)));
    else {
        // What the viewport keeps, a crop being edited included: those it shows red go.
        const auto model=transform_.matrix();
        auto stack=modifiers_;if (!modifierStack_) {Modifier m;m.crop=crop_;stack={m};}
        const CompiledModifiers modifiers(stack);
        for (const auto &point:frame_->points) count+=keepsPreviewPoint(point,model,modifiers,frame_->greensApplied);
    }
    visibleSplats_=count;visibleSplatsSerial_=frameSerial_;visibleSplatsDirty_=false;visibleSplatsClock_.restart();
    return count;
}
void Viewport::setPlaybackTime(double seconds,double duration) {
    // The statistics timer refreshes this label during playback. Repainting the
    // Gaussian scene here would draw the old frame while the worker decodes the new one.
    playbackTimeText_=tr("%1 s / %2 s").arg(seconds,0,'f',3).arg(duration,0,'f',3);
    if (!playbackPlaying_) updateStatistics();
}
void Viewport::setTransform(const Transform &transform) {
    if (transform_.position==transform.position && transform_.rotation==transform.rotation && transform_.scale==transform.scale && transform_.shear==transform.shear) return;
    transform_=transform;visibleSplatsDirty_=true;selfShadowGeometryDirty_=selfShadowMaskDirty_=true;update();
}
void Viewport::setCamera(const Camera &camera) {
    focusTimer_.stop();orbitInertiaTimer_.stop();orbitDragging_=false;camera_ = camera;
    if (camera_.preset==ViewPreset::Free) { camera_.orthographic = false; camera_.pitch = std::clamp(camera_.pitch,-89.0f,89.0f); }
    viewCube_->setCamera(camera_); update();
}
void Viewport::setPointSize(float size) { if (pointSize_ != size) { pointSize_ = size; update(); } }
void Viewport::setSplatShDegree(int degree) { degree = std::clamp(degree,-1,3); if (splatShDegree_ != degree) { splatShDegree_ = degree; update(); } }
void Viewport::setSplatAntialiasing(bool antialiased) { if (splatAntialiasing_ != antialiased) { splatAntialiasing_ = antialiased; update(); } }
void Viewport::setSplatRendering(bool splats) { if (splats_ != splats) { splats_ = splats; splatsDirty_ = frameDirty_ = true; update(); } }
void Viewport::setDisplayControls(QWidget *controls) {
    displayControls_=controls;viewCube_->setDisplayControls(controls);
}
void Viewport::setGrid(bool enabled) { if (grid_ != enabled) { grid_ = enabled; update(); } }
void Viewport::setAxes(bool enabled) { if (axes_ != enabled) { axes_ = enabled; update(); } }
void Viewport::setFrontMarker(bool enabled) { if (frontMarker_ != enabled) { frontMarker_ = enabled; update(); } }
QColor Viewport::overlayText() const { return lightBackground_ ? QColor(64,66,70) : EditorTheme::mutedText(); }
void Viewport::setLightBackground(bool light) {
    if (lightBackground_==light) return;
    lightBackground_ = light; viewCube_->setLightBackground(light);
    statistics_->setStyleSheet(QString("color: %1; font-family: 'Segoe UI'; font-size: 9pt; background: transparent;").arg(overlayText().name()));
    update();
}
void Viewport::fit(const QVector3D &minimum, const QVector3D &maximum) {
    focusTimer_.stop();orbitInertiaTimer_.stop();const auto m = transform_.matrix();
    camera_.target = m.map((minimum+maximum)*0.5f);
    float radius = 0;
    for (int i = 0; i < 8; ++i) {
        QVector3D p((i&1)?maximum.x():minimum.x(), (i&2)?maximum.y():minimum.y(), (i&4)?maximum.z():minimum.z());
        radius = std::max(radius, (m.map(p)-camera_.target).length());
    }
    camera_.distance = std::max(0.1f, radius / std::sin(qDegreesToRadians(22.5f)) * 1.15f);
    update(); emit cameraChanged();
}
std::vector<QVector3D> Viewport::visibleWorldPoints() const {
    std::vector<QVector3D> points;if (!frame_) return points;points.reserve(frame_->points.size());const auto model=transform_.matrix();
    auto stack=modifiers_;if (!modifierStack_) {Modifier m;m.crop=crop_;stack={m};}CompiledModifiers modifiers(stack);
    for (const auto &point:frame_->points) {
        const auto world=model.map({point.position[0],point.position[1],point.position[2]});
        if (!std::isfinite(world.x()) || !std::isfinite(world.y()) || !std::isfinite(world.z())) continue;
        if (keepsPreviewPoint(point,model,modifiers,frame_->greensApplied,cropEditing_ && crop_.showRemovedInRed)) points.push_back(world);
    }return points;
}
bool Viewport::focusVisible() {
    focusTimer_.stop();const auto points=visibleWorldPoints();bool any=false;QVector3D minimum,maximum;
    auto include=[&](QVector3D p) {if (!any) {minimum=maximum=p;any=true;}else for (int axis=0;axis<3;++axis) {minimum[axis]=std::min(minimum[axis],p[axis]);maximum[axis]=std::max(maximum[axis],p[axis]);}};
    for (const auto &point:points) include(point);
    if (ghostEnabled_ && ghostOpacity_>0) for (const auto &point:ghostPoints_) include({point.position[0],point.position[1],point.position[2]});
    if (!any) return false;camera_.target=(minimum+maximum)*.5f;
    const float radius=(maximum-minimum).length()*.5f,aspect=float(width())/std::max(1,height());
    const float halfAngle=std::atan(std::tan(qDegreesToRadians(22.5f))*std::min(1.f,aspect));camera_.distance=std::max(.1f,radius/std::sin(halfAngle)*1.15f);
    update();emit cameraChanged();return true;
}
bool Viewport::setGhost(bool enabled) {
    if (enabled==ghostEnabled_) return ghostEnabled_;
    ghostPoints_.clear();if (enabled) {for (const auto &p:visibleWorldPoints()) ghostPoints_.push_back({{p.x(),p.y(),p.z()}});ghostTime_=frame_ ? frame_->seconds : 0;}
    ghostEnabled_=enabled && !ghostPoints_.empty();ghostDirty_=true;
    if (!ghostEnabled_ && initialized_) {makeCurrent();ghostFramebuffer_.reset();glBindBuffer(GL_ARRAY_BUFFER,ghostBuffer_);glBufferData(GL_ARRAY_BUFFER,0,nullptr,GL_STATIC_DRAW);doneCurrent();}
    update();emit ghostChanged(ghostEnabled_);return ghostEnabled_;
}
void Viewport::setGhostOpacity(float opacity) {
    if (!std::isfinite(opacity)) return;
    ghostOpacity_=std::clamp(opacity,0.0f,1.0f);update();
}
void Viewport::drawGhost(const QMatrix4x4 &viewProjection,const QSize &pixels,float dpr) {
    if (!ghostEnabled_ || ghostPoints_.empty() || ghostOpacity_<=0) return;
    if (!ghostFramebuffer_ || ghostFramebuffer_->size()!=pixels) {
        QOpenGLFramebufferObjectFormat format;format.setInternalTextureFormat(GL_RGBA8);ghostFramebuffer_=std::make_unique<QOpenGLFramebufferObject>(pixels,format);
        if (!ghostFramebuffer_->isValid()) {emit renderFailed(tr("Could not create the ghost overlay framebuffer."));return;}
    }
    // Draw an opaque white mask first, then blend once per pixel. Dense or
    // overlapping points must not accumulate into an opaque reference layer.
    ghostFramebuffer_->bind();glViewport(0,0,pixels.width(),pixels.height());glDisable(GL_DEPTH_TEST);glDisable(GL_BLEND);glDepthMask(GL_FALSE);glEnable(GL_PROGRAM_POINT_SIZE);
    glClearColor(0,0,0,0);glClear(GL_COLOR_BUFFER_BIT);glBindVertexArray(ghostVao_);
    if (ghostDirty_) {glBindBuffer(GL_ARRAY_BUFFER,ghostBuffer_);glBufferData(GL_ARRAY_BUFFER,GLsizeiptr(ghostPoints_.size()*sizeof(GhostPoint)),ghostPoints_.data(),GL_STATIC_DRAW);ghostDirty_=false;}
    ghostShader_->bind();ghostShader_->setUniformValue("viewProjection",viewProjection);ghostShader_->setUniformValue("pointSize",pointSize_*dpr);glDrawArrays(GL_POINTS,0,GLsizei(ghostPoints_.size()));ghostShader_->release();
    glBindFramebuffer(GL_FRAMEBUFFER,defaultFramebufferObject());glViewport(0,0,pixels.width(),pixels.height());
    glDisable(GL_PROGRAM_POINT_SIZE);glEnable(GL_BLEND);glBlendFunc(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA);glActiveTexture(GL_TEXTURE0);glBindTexture(GL_TEXTURE_2D,ghostFramebuffer_->texture());
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    ghostCompositeShader_->bind();ghostCompositeShader_->setUniformValue("ghostMask",0);ghostCompositeShader_->setUniformValue("outlineWidth",dpr);ghostCompositeShader_->setUniformValue("ghostOpacity",ghostOpacity_);glBindVertexArray(ghostCompositeVao_);glDrawArrays(GL_TRIANGLES,0,3);ghostCompositeShader_->release();glDisable(GL_BLEND);glDepthMask(GL_TRUE);
}
void Viewport::mousePressEvent(QMouseEvent *event) {
    focusTimer_.stop();orbitInertiaTimer_.stop();orbitVelocity_={};
    orbitDragging_=viewerMode_ && event->button()==Qt::LeftButton && !(event->modifiers() & Qt::ShiftModifier);
    if (orbitDragging_) orbitSampleClock_.start();
    lastMouse_ = event->position().toPoint(); setFocus();
    if (selectTool_==SelectTool::Paint) {
        // On the mesh the left button paints, and the right one its opposite; anywhere else the
        // left one orbits and the right or middle one pans.
        hover_ = event->position();
        QVector3D at; const bool on = paintHitTest_ && paintHitTest_(event->position(),&at);
        if (on) { paintOver_ = true; paintHoverPoint_ = at; }
        if (on && (event->button()==Qt::LeftButton || (event->button()==Qt::RightButton && paintOpposite_))) {
            paintDrag_ = 1; paintButton_ = event->button();
            emit paintStroke(event->position(),0,event->button(),event->modifiers()); update(); event->accept(); return;
        }
        paintDrag_ = event->button()==Qt::LeftButton ? 2 : 3; event->accept(); return;
    }
    if (selectTool_ != SelectTool::None && event->button()==Qt::LeftButton) {
        selecting_ = true; stroke_ = QPainterPath(event->position()); hover_ = event->position();
        strokeMode_ = (event->modifiers() & Qt::AltModifier) ? SelectMode::Subtract : (event->modifiers() & Qt::ControlModifier) ? SelectMode::Replace : SelectMode::Add;
        update(); event->accept(); return;
    }
    pickPress_ = event->button()==Qt::LeftButton ? event->position() : QPointF(-1e9,-1e9);
    if (event->button()==Qt::LeftButton && !(event->modifiers() & Qt::ShiftModifier)) {
        const int handle = pickHandle(event->position());
        if (handle >= 0) { beginManipulation(handle,event->position()); event->accept(); return; }
    }
    QOpenGLWidget::mousePressEvent(event);
}
void Viewport::mouseMoveEvent(QMouseEvent *event) {
    const QPoint delta = event->position().toPoint() - lastMouse_; lastMouse_ = event->position().toPoint();
    if (selectTool_ != SelectTool::None) {
        hover_ = event->position();
        if (selectTool_==SelectTool::Paint) {
            if (paintDrag_==1) emit paintStroke(event->position(),1,paintButton_,event->modifiers());
            else if (paintDrag_==2 || paintDrag_==3) {
                if (paintDrag_==2) orbit(-delta.x()*0.3f,delta.y()*0.3f);
                else { const auto inv = viewMatrix().inverted(); camera_.target += inv.mapVector({-float(delta.x()),float(delta.y()),0}) * (camera_.distance*0.0015f); }
                viewCube_->setCamera(camera_); update(); emit cameraChanged(); return;
            }
            QVector3D at; paintOver_ = paintHitTest_ && paintHitTest_(event->position(),&at);
            if (paintOver_) paintHoverPoint_ = at;
            update(); return;
        }
        if (selecting_) { stroke_.lineTo(event->position()); update(); return; }
        // Picking: the right button orbits, the middle one pans.
        if (event->buttons() & Qt::RightButton) orbit(-delta.x()*0.3f,delta.y()*0.3f);
        else if (event->buttons() & Qt::MiddleButton) { const auto inv = viewMatrix().inverted(); camera_.target += inv.mapVector({-float(delta.x()),float(delta.y()),0}) * (camera_.distance*0.0015f); }
        else { update(); return; }
        viewCube_->setCamera(camera_); update(); emit cameraChanged(); return;
    }
    if (event->buttons() & Qt::RightButton || event->buttons() & Qt::MiddleButton ||
        (event->buttons() & Qt::LeftButton && event->modifiers() & Qt::ShiftModifier)) {
        if (dragging_) { dragging_ = false; ignoreLeftUntilRelease_ = true; }
        const auto inv = viewMatrix().inverted();
        camera_.target += inv.mapVector({-float(delta.x()),float(delta.y()),0}) * (camera_.distance*0.0015f);
    } else if (event->buttons() & Qt::LeftButton) {
        if (ignoreLeftUntilRelease_) return;
        if (dragging_) { updateManipulation(event->position()); event->accept(); return; }
        const float yaw=-delta.x()*0.3f,pitch=delta.y()*0.3f;
        orbit(yaw,pitch);
        if (orbitDragging_ && !delta.isNull()) {
            const float seconds=std::max(0.008f,float(orbitSampleClock_.restart()/1000.0));
            QVector2D sample(yaw/seconds,pitch/seconds);
            if (sample.length()>180.f) sample*=180.f/sample.length();
            orbitVelocity_=orbitVelocity_*0.5f+sample*0.5f;
        }
    } else {
        const int handle = pickHandle(event->position());
        if (hoverHandle_ != handle) { hoverHandle_ = handle; update(); }
        if (handle >= 0 || pointPicking_) setCursor(Qt::CrossCursor); else unsetCursor();
        return;
    }
    viewCube_->setCamera(camera_); update(); emit cameraChanged();
}
void Viewport::mouseReleaseEvent(QMouseEvent *event) {
    if (viewerMode_ && event->button()==Qt::LeftButton && orbitDragging_) {
        orbitDragging_=false;
        if (!ignoreLeftUntilRelease_ && orbitSampleClock_.isValid() && orbitSampleClock_.elapsed()<80 && orbitVelocity_.length()>5.f) {
            orbitInertiaClock_.start();orbitInertiaTimer_.start();
        }
    }
    if (selectTool_==SelectTool::Paint && paintDrag_) {
        const bool painting = paintDrag_==1 && event->button()==paintButton_;
        if (painting) emit paintStroke(event->position(),2,paintButton_,event->modifiers());
        if (painting || (paintDrag_==2 && event->button()==Qt::LeftButton) || (paintDrag_==3 && event->button()!=Qt::LeftButton)) paintDrag_ = 0;
        update(); event->accept(); return;
    }
    if (selecting_ && event->button()==Qt::LeftButton) {
        selecting_ = false; stroke_.lineTo(event->position());
        QPainterPath region = selectTool_==SelectTool::Lasso ? stroke_ : brushRegion(stroke_,brushRadius_);
        if (selectTool_==SelectTool::Lasso) region.closeSubpath();
        auto records = recordsInside(region); stroke_ = QPainterPath(); update();
        emit selectionStroke(std::move(records),strokeMode_); event->accept(); return;
    }
    // A click that stayed put: with Alt, on a marker, asks for that marker to go; otherwise,
    // while placing, places one. One that moved was an orbit.
    if (event->button()==Qt::LeftButton && !dragging_ && QLineF(pickPress_,event->position()).length()<=4) {
        pickPress_ = QPointF(-1e9,-1e9);
        if (lighting_ && !lights_.isEmpty() && !pointPicking_) {
            // Over a light's icon: that light; elsewhere, none.
            emit lightClicked(lightAt(event->position()));
        } else if (event->modifiers() & Qt::AltModifier) {
            int nearest=0;double best=11*11;
            for (int i=0;i<viewMarkers_.size();++i) {
                const auto &marker=viewMarkers_[i];
                if (marker.suggested || (i<int(markerHidden_.size()) && markerHidden_[size_t(i)])) continue;QPointF at;if (!projectPoint(marker.world,&at)) continue;
                const QPointF d=at-event->position();const double d2=d.x()*d.x()+d.y()*d.y();if (d2<best) {best=d2;nearest=marker.number;}
            }
            if (nearest) emit markerRemoveRequested(nearest);
        } else if (pointPicking_) {QVector3D point; if (pickPoint(event->position(),&point)) emit pointPicked(point);}
    }
    if (event->button()==Qt::LeftButton) {
        if (dragging_) updateManipulation(event->position());
        dragging_ = false; ignoreLeftUntilRelease_ = false; hoverHandle_ = pickHandle(event->position()); update();
    }
    QOpenGLWidget::mouseReleaseEvent(event);
}
void Viewport::mouseDoubleClickEvent(QMouseEvent *event) {
    orbitInertiaTimer_.stop();orbitDragging_=false;
    // With a brush the second click is a press like the first: it paints, the view stays.
    if (selectTool_==SelectTool::Paint) { mousePressEvent(event); return; }
    // On a gizmo handle a double-click is a press like any other; elsewhere it focuses.
    if (event->button()==Qt::LeftButton && !(event->modifiers() & Qt::ShiftModifier) && pickHandle(event->position())<0) {
        lastMouse_ = event->position().toPoint(); ignoreLeftUntilRelease_ = true; // the second press does not orbit
        QVector3D point; if (pickPoint(event->position(),&point)) focusOn(point);
        event->accept(); return;
    }
    QOpenGLWidget::mouseDoubleClickEvent(event);
}
QImage Viewport::cleanImage(int side) {
    cleanCapture_ = true; QImage image = grabFramebuffer(); cleanCapture_ = false; update();
    if (image.isNull()) return image;
    const int square = std::min(image.width(),image.height());
    image = image.copy((image.width()-square)/2,(image.height()-square)/2,square,square).convertToFormat(QImage::Format_RGB32);
    return image.scaled(side,side,Qt::IgnoreAspectRatio,Qt::SmoothTransformation);
}
void Viewport::setViewMarkers(const QVector<ViewMarker> &markers) {
    auto same=[](const ViewMarker &a,const ViewMarker &b) {return a.world==b.world && a.number==b.number && a.paired==b.paired && a.selected==b.selected && a.suggested==b.suggested;};
    if (markers.size()==viewMarkers_.size() && std::equal(markers.begin(),markers.end(),viewMarkers_.begin(),same)) return;
    viewMarkers_=markers;markerHiddenValid_=false;update();
}
void Viewport::setBusyText(const QString &text) {if (busyText_!=text) {busyText_=text;update();}}
bool Viewport::nearestVisiblePoint(const QVector3D &near, QVector3D *found) const {
    if (!frame_) return false;
    const QVector3D world=near; // `found` may be `near` itself: keep where the search is from
    const auto model=transform_.matrix();auto stack=modifiers_;if (!modifierStack_) {Modifier m;m.crop=crop_;stack={m};}
    const CompiledModifiers modifiers(stack);float best=std::numeric_limits<float>::max();
    for (const auto &point:pickablePoints()) {
        if (!keepsPreviewPoint(point,model,modifiers,frame_->greensApplied)) continue;
        if (splats_ && size_t(point.id)<frame_->records.size() && frame_->records[size_t(point.id)].color[3]<.2f) continue; // faint ones are no surface
        const QVector3D p=model.map({point.position[0],point.position[1],point.position[2]});const float d=(p-world).lengthSquared();
        if (d<best) {best=d;*found=p;}
    }
    return best<std::numeric_limits<float>::max();
}
// A marker is hidden when the splats in front of it, a centimetre or more nearer, let less
// than a third of the light through where it is drawn - as picking decides what is under a
// pixel. Worked out again only when the view, the frame or the markers change.
void Viewport::updateMarkerOcclusion(const QMatrix4x4 &model, const QMatrix4x4 &view, const QMatrix4x4 &viewProjection) {
    if (markerHiddenValid_ && markerHiddenFrame_==frameSerial_ && markerHiddenView_==viewProjection && markerHiddenSplats_==splats_ && markerHidden_.size()==size_t(viewMarkers_.size())) return;
    markerHiddenValid_=true;markerHiddenFrame_=frameSerial_;markerHiddenView_=viewProjection;markerHiddenSplats_=splats_;
    std::vector<QVector3D> worlds;for (const auto &m:viewMarkers_) worlds.push_back(m.world);
    markerHidden_=hiddenBySplats(worlds,model,view,viewProjection);
}
// Which of these world points the splats in front hide: where what lies in front along the
// pixel lets less than a third of the light through (points: any point drawn over it).
std::vector<bool> Viewport::hiddenBySplats(const std::vector<QVector3D> &worlds, const QMatrix4x4 &model, const QMatrix4x4 &view, const QMatrix4x4 &viewProjection) const {
    const size_t count=worlds.size();std::vector<bool> hidden(count,false);if (!frame_ || !count || width()<1 || height()<1) return hidden;
    std::vector<size_t> rayOf(count,size_t(-1));std::vector<QPointF> rays;
    for (size_t i=0;i<count;++i) {
        const QVector4D clip=viewProjection*QVector4D(worlds[i],1);if (clip.w()<=1e-5f) continue;
        rayOf[i]=rays.size();rays.push_back({(clip.x()/clip.w()+1)*width()*0.5,(1-clip.y()/clip.w())*height()*0.5});
    }
    const auto along=splatsAlong(rays,model,view,viewProjection,false);
    for (size_t i=0;i<count;++i) {
        if (rayOf[i]==size_t(-1)) continue;
        const float depth=-view.map(worlds[i]).z();double light=1;
        for (const auto &h:along[rayOf[i]]) if (h.depth<depth-.01f) light*=1-h.alpha;
        hidden[i]=light<1.0/3;
    }
    return hidden;
}
std::vector<bool> Viewport::hiddenFromView(const std::vector<QVector3D> &worlds) const {
    const auto view=viewMatrix();return hiddenBySplats(worlds,transform_.matrix(),view,projectionMatrix()*view);
}
std::vector<std::vector<Viewport::RayHit>> Viewport::splatsAlong(const std::vector<QPointF> &screens, const QMatrix4x4 &model, const QMatrix4x4 &view, const QMatrix4x4 &viewProjection, bool showRemoved) const {
    std::vector<std::vector<RayHit>> hits(screens.size());if (!frame_ || screens.empty() || width()<1 || height()<1) return hits;
    auto stack = modifiers_; if (!modifierStack_) { Modifier m; m.crop = crop_; stack = {m}; }
    const CompiledModifiers modifiers(stack);
    const float modelScale = std::cbrt(std::abs(model.determinant()));
    const bool orthographic = camera_.orthographic && camera_.preset!=ViewPreset::Free;
    const float tangent = std::tan(qDegreesToRadians(22.5f)), pixelsAtUnitDepth = height()*0.5f/tangent;
    const float orthographicPixels = height()*0.5f/std::max(1e-6f,camera_.distance*tangent);
    // Each ray in the capture's own space, where a splat is its record; the parameter along
    // it is the same in both spaces, and the view depth grows linearly with it.
    const QMatrix4x4 toWorld = viewProjection.inverted(), toCapture = model.inverted();
    struct Ray { QPointF screen; QVector3D origin, direction; float depth0, depthStep; };
    std::vector<Ray> rays(screens.size());
    for (size_t k=0;k<screens.size();++k) {
        const float x = float(screens[k].x()*2/width()-1), y = float(1-screens[k].y()*2/height());
        const QVector3D o = (toWorld*QVector4D(x,y,-1,1)).toVector3DAffine(), d = ((toWorld*QVector4D(x,y,1,1)).toVector3DAffine()-o).normalized();
        const float depth = -view.map(o).z();
        rays[k] = {screens[k],toCapture.map(o),toCapture.mapVector(d),depth,-view.map(o+d).z()-depth};
    }
    const bool asSplats = splats_ && !frame_->records.empty();
    for (const auto &point : pickablePoints()) {
        const QVector3D centre(point.position[0],point.position[1],point.position[2]), p = model.map(centre);
        if (!std::isfinite(p.x()) || !std::isfinite(p.y()) || !std::isfinite(p.z())) continue;
        const QVector4D clip = viewProjection*QVector4D(p,1); if (clip.w()<=1e-5f) continue;
        const float depth = -view.map(p).z(); if (depth<=0) continue;
        const float sx = (clip.x()/clip.w()+1)*width()*0.5f, sy = (1-clip.y()/clip.w())*height()*0.5f;
        if (!asSplats) {
            const float r = std::max(pointSize_*0.5f,3.f); bool over = false;
            for (const auto &ray:rays) { const float dx = sx-float(ray.screen.x()), dy = sy-float(ray.screen.y()); over |= dx*dx+dy*dy<=r*r; }
            if (!over || !keepsPreviewPoint(point,model,modifiers,frame_->greensApplied,showRemoved)) continue;
            for (size_t k=0;k<rays.size();++k) { const float dx = sx-float(rays[k].screen.x()), dy = sy-float(rays[k].screen.y()); if (dx*dx+dy*dy<=r*r) hits[k].push_back({depth,1}); }
            continue;
        }
        const size_t id = size_t(point.id); if (id>=frame_->records.size()) continue;
        const auto &record = frame_->records[id];
        // Cheap rejection on screen first, from the largest axis: nothing beyond can reach a ray.
        const float pixels = orthographic ? orthographicPixels : pixelsAtUnitDepth/depth;
        const float reach = 3*std::max(0.7f,std::max({record.scale[0],record.scale[1],record.scale[2]})*modelScale*pixels)+1;
        bool near = false;
        for (const auto &ray:rays) { const float dx = sx-float(ray.screen.x()), dy = sy-float(ray.screen.y()); near |= dx*dx+dy*dy<=reach*reach; }
        if (!near || !keepsPreviewPoint(point,model,modifiers,frame_->greensApplied,showRemoved)) continue;
        // The splat's own ellipsoid, each axis widened by half a pixel as the renderer's
        // antialiasing widens it, so a long thin splat stops light only where a ray crosses it.
        const float widen = 0.5f/std::max(1e-12f,pixels*modelScale);
        const auto *r = record.rotation; const auto axes = QQuaternion(r[3],r[0],r[1],r[2]).normalized().toRotationMatrix();
        QVector3D inverse[3];
        for (int a=0;a<3;++a) inverse[a] = QVector3D(axes(0,a),axes(1,a),axes(2,a))/std::sqrt(record.scale[a]*record.scale[a]+widen*widen);
        const float opacity = std::min(0.99f,record.color[3]);
        for (size_t k=0;k<rays.size();++k) {
            const QVector3D o = rays[k].origin-centre;
            const QVector3D ol(QVector3D::dotProduct(o,inverse[0]),QVector3D::dotProduct(o,inverse[1]),QVector3D::dotProduct(o,inverse[2]));
            const QVector3D vl(QVector3D::dotProduct(rays[k].direction,inverse[0]),QVector3D::dotProduct(rays[k].direction,inverse[1]),QVector3D::dotProduct(rays[k].direction,inverse[2]));
            const float vv = vl.lengthSquared(); if (vv<1e-20f) continue;
            // Where the ray comes closest to the centre in the splat's units: its densest point.
            const float t = -QVector3D::dotProduct(ol,vl)/vv; if (t<=0) continue;
            const float distance = (ol+vl*t).lengthSquared(); if (distance>9) continue;
            const float alpha = opacity*std::exp(-0.5f*distance); if (alpha<1.f/255) continue;
            hits[k].push_back({rays[k].depth0+t*rays[k].depthStep,alpha});
        }
    }
    return hits;
}
void Viewport::setPointPicking(bool picking, const QString &hint) {
    if (pointPicking_==picking && pickHint_==hint) return;
    pointPicking_=picking;pickHint_=hint;if (picking) setTransformMode(TransformMode::None);
    setCursor(picking ? Qt::CrossCursor : Qt::ArrowCursor);if (!picking) unsetCursor();update();
}
void Viewport::setSelectTool(SelectTool tool, float radius) {
    if (tool!=SelectTool::None) { setTransformMode(TransformMode::None); setMouseTracking(true); }
    if (selectTool_==tool && brushRadius_==radius) return;
    selectTool_ = tool; brushRadius_ = std::max(1.f,radius); selecting_ = false; stroke_ = QPainterPath(); update();
}
QPainterPath Viewport::brushRegion(const QPainterPath &path, float radius) {
    QPainterPathStroker stroker; stroker.setWidth(2*radius); stroker.setCapStyle(Qt::RoundCap); stroker.setJoinStyle(Qt::RoundJoin);
    QPainterPath region = stroker.createStroke(path); region.addEllipse(path.pointAtPercent(0),radius,radius);
    region.setFillRule(Qt::WindingFill); return region.simplified();
}
std::vector<uint32_t> Viewport::recordsInside(const QPainterPath &region) const {
    std::vector<uint32_t> records; if (!frame_ || region.isEmpty()) return records;
    const auto model = transform_.matrix(), viewProjection = projectionMatrix()*viewMatrix();
    auto stack = modifiers_; if (!modifierStack_) { Modifier m; m.crop = crop_; stack = {m}; }
    const CompiledModifiers modifiers(stack);
    const QRectF bounds = region.boundingRect();
    for (const auto &point : frame_->points) {
        const QVector3D p = model.map({point.position[0],point.position[1],point.position[2]});
        if (!keepsPreviewPoint(point,model,modifiers,frame_->greensApplied,cropEditing_ && crop_.showRemovedInRed)) continue;
        const QVector4D clip = viewProjection*QVector4D(p,1); if (clip.w()<=1e-5f || clip.z()<-clip.w() || clip.z()>clip.w()) continue;
        const QPointF screen((clip.x()/clip.w()+1)*width()*0.5,(1-clip.y()/clip.w())*height()*0.5);
        if (bounds.contains(screen) && region.contains(screen)) records.push_back(uint32_t(point.id));
    }
    std::sort(records.begin(),records.end()); records.erase(std::unique(records.begin(),records.end()),records.end());
    return records;
}
void Viewport::focusOn(const QVector3D &point) {
    if (!std::isfinite(point.x()) || !std::isfinite(point.y()) || !std::isfinite(point.z())) return;
    focusFrom_ = camera_.target; focusTo_ = point; focusClock_.start(); focusTimer_.start();
}
bool Viewport::pickPoint(const QPointF &screen, QVector3D *world) const {
    if (!frame_ || width()<1 || height()<1) return false;
    const auto model = transform_.matrix(), view = viewMatrix(), viewProjection = projectionMatrix()*view;
    QVector3D origin, direction; mouseRay(screen,&origin,&direction);
    const float z0 = -view.map(origin).z(), z1 = -view.map(origin+direction).z(); if (std::abs(z1-z0)<1e-9f) return false;
    auto at = [&](float depth) { return origin + direction*((depth-z0)/(z1-z0)); };
    const bool asSplats = splats_ && !frame_->records.empty();
    // Rays: the cursor's and a ring 3 px around it, so neither one stray splat nor a gap
    // between splats decides alone.
    constexpr int Rays = 7; constexpr float Ring = 3;
    std::vector<QPointF> screens{screen};
    if (asSplats) for (int k=0;k<Rays-1;++k) { const float angle = float(k)*float(M_PI)/3; screens.push_back(screen+QPointF(Ring*std::cos(angle),Ring*std::sin(angle))); }
    auto hits = splatsAlong(screens,model,view,viewProjection,cropEditing_ && crop_.showRemovedInRed);
    if (!asSplats) {
        if (hits[0].empty()) return false;
        *world = at(std::min_element(hits[0].begin(),hits[0].end(),[](const RayHit &a,const RayHit &b) {return a.depth<b.depth;})->depth); return true;
    }
    // Each ray, front to back: the depth where half the light is stopped. A ray that stops
    // less, through faint floaters only, finds no surface rather than the floaters.
    std::vector<float> depths;
    for (auto &ray : hits) {
        std::sort(ray.begin(),ray.end(),[](const RayHit &a,const RayHit &b) {return a.depth<b.depth;});
        float transmittance = 1;
        for (const auto &h : ray) { transmittance *= 1-h.alpha; if (transmittance<0.5f) { depths.push_back(h.depth); break; } }
    }
    // Most rays must find the surface; their median depth is where it is under the cursor.
    if (depths.size()*2<=hits.size()) return false;
    const auto median = depths.begin()+depths.size()/2; std::nth_element(depths.begin(),median,depths.end());
    *world = at(*median); return true;
}
void Viewport::keyReleaseEvent(QKeyEvent *event) {
    if (selectTool_!=SelectTool::None && (event->key()==Qt::Key_Alt || (selectTool_==SelectTool::Paint && (event->key()==Qt::Key_Control || event->key()==Qt::Key_Shift)))) update();
    QOpenGLWidget::keyReleaseEvent(event);
}
void Viewport::keyPressEvent(QKeyEvent *event) {
    if (selectTool_!=SelectTool::None && (event->key()==Qt::Key_Alt || (selectTool_==SelectTool::Paint && (event->key()==Qt::Key_Control || event->key()==Qt::Key_Shift)))) update();
    if (handleViewKey(event->key(),event->modifiers())) { event->accept(); return; }
    if (event->key()==Qt::Key_Escape) { setTransformMode(TransformMode::None); emit escapePressed(); event->accept(); return; }
    if (event->key()==Qt::Key_Return || event->key()==Qt::Key_Enter) { emit enterPressed(); event->accept(); return; }
    if (event->key()==Qt::Key_Backspace) { emit backspacePressed(); event->accept(); return; }
    if (!event->modifiers() && !viewerMode_) {
        if (event->isAutoRepeat() && (event->key()==Qt::Key_G || event->key()==Qt::Key_R || event->key()==Qt::Key_S)) { event->accept(); return; }
        if (event->key()==Qt::Key_G) { activateTransformShortcut(TransformMode::Move); event->accept(); return; }
        if (event->key()==Qt::Key_R) { activateTransformShortcut(TransformMode::Rotate); event->accept(); return; }
        if (event->key()==Qt::Key_S) { activateTransformShortcut(TransformMode::Scale); event->accept(); return; }
    }
    QOpenGLWidget::keyPressEvent(event);
}
void Viewport::wheelEvent(QWheelEvent *event) {
    focusTimer_.stop();orbitInertiaTimer_.stop();orbitDragging_=false;
    if (dragging_) { dragging_ = false; ignoreLeftUntilRelease_ = true; }
    if (selectTool_==SelectTool::Paint && (event->modifiers() & (Qt::ControlModifier|Qt::ShiftModifier|Qt::AltModifier))) {
        // Windows turns Alt + wheel into a horizontal wheel.
        const int delta = event->angleDelta().y() ? event->angleDelta().y() : event->angleDelta().x();
        if (!(paintDrag_==1) && delta) emit paintWheel(event->modifiers() & Qt::ControlModifier ? 0 : event->modifiers() & Qt::ShiftModifier ? 1 : 2, delta/120 ? delta/120 : (delta>0 ? 1 : -1));
        event->accept(); return;
    }
    if (selectTool_==SelectTool::Brush && (event->modifiers() & Qt::ControlModifier)) {
        if (!selecting_ && event->angleDelta().y()) emit brushRadiusRequested(brushRadius_ * std::pow(1.15f, event->angleDelta().y()/120.0f));
        event->accept(); return;
    }
    camera_.distance = std::clamp(camera_.distance * std::pow(0.85f, event->angleDelta().y()/120.0f), 0.001f, 1e7f);
    update(); emit cameraChanged();
}

void Viewport::setTransformMode(TransformMode mode) {
    if (mode_==mode) return;
    cancelManipulation(); mode_ = mode; hoverHandle_ = -1; unsetCursor(); update();
    emit transformModeChanged(mode);
}
void Viewport::toggleTransformMode(TransformMode mode) { setTransformMode(mode_==mode ? TransformMode::None : mode); }
void Viewport::activateTransformShortcut(TransformMode mode) {
    if (mode==TransformMode::None) return;
    if (mode_!=mode) setTransformMode(mode);
    // Repeating the key toggles the scene's choice, unless the space is forced right now.
    else if (!(cropEditing_ && mode==TransformMode::Scale))
        setCoordinateSpace(mode,chosenCoordinateSpace(mode)==CoordinateSpace::Global ? CoordinateSpace::Local : CoordinateSpace::Global);
}
Transform Viewport::editableTransform() const { return gizmoTarget_ ? *gizmoTarget_ : cropEditing_ ? crop_.transform : transform_; }
CoordinateSpace Viewport::coordinateSpace(TransformMode mode) const {
    // A crop is always scaled in its own axes: that is what its dimensions are measured in.
    // Move and Rotate keep the scene's choice.
    if (cropEditing_ && mode==TransformMode::Scale) return CoordinateSpace::Local;
    return mode==TransformMode::None ? CoordinateSpace::Global : spaces_[int(mode)-1];
}
CoordinateSpace Viewport::chosenCoordinateSpace(TransformMode mode) const {
    return mode==TransformMode::None ? CoordinateSpace::Global : spaces_[int(mode)-1];
}
void Viewport::setCoordinateSpace(TransformMode mode,CoordinateSpace space) {
    if (mode==TransformMode::None || spaces_[int(mode)-1]==space) return;
    cancelManipulation(); spaces_[int(mode)-1] = space; hoverHandle_ = -1; update();
}
Transform Viewport::displayedTransform() const {
    Transform result = editableTransform(); const auto world = editableParent()*result.matrix();
    if (coordinateSpace(TransformMode::Move)==CoordinateSpace::Global) result.position = world.column(3).toVector3D();
    if (coordinateSpace(TransformMode::Rotate)==CoordinateSpace::Global) result.rotation = Transform::fromMatrix(world).rotation;
    if (coordinateSpace(TransformMode::Scale)==CoordinateSpace::Global) for (int i=0; i<3; ++i)
        result.scale[i] = QVector3D(world(i,0),world(i,1),world(i,2)).length();
    return result;
}
Transform Viewport::worldTransformed(const Transform &start,const QMatrix4x4 &delta) const {
    const auto parent = editableParent(); const auto pivot = parent.map(start.position);
    QMatrix4x4 around; around.translate(pivot); around *= delta; around.translate(-pivot);
    Transform result = Transform::fromMatrix(parent.inverted()*around*parent*start.matrix());
    result.position = start.position; // Rotation/scale keep the capture origin or cylinder base fixed.
    return result;
}
void Viewport::setDisplayedComponent(int group,int axis,float value) {
    cancelManipulation(); Transform target = editableTransform();
    if (coordinateSpace(TransformMode(group+1))==CoordinateSpace::Local) {
        (group==0 ? target.position : group==1 ? target.rotation : target.scale)[axis] = value;
    } else if (group==0) {
        auto position = displayedTransform().position; position[axis] = value;
        target.position = editableParent().inverted().map(position);
    } else if (group==1) {
        Transform worldRotation; worldRotation.rotation = displayedTransform().rotation;
        const auto previous = worldRotation.rotationMatrix(); worldRotation.rotation[axis] = value;
        target = worldTransformed(target,worldRotation.rotationMatrix()*previous.inverted());
    } else {
        const float current = displayedTransform().scale[axis];
        QVector3D factor(1,1,1); factor[axis] = value/std::max(current,1e-8f);
        QMatrix4x4 delta; delta.scale(factor); target = worldTransformed(target,delta);
    }
    applyEditableTransform(target);
}
QMatrix4x4 Viewport::editableParent() const { return QMatrix4x4(); }
QVector3D Viewport::editablePivot() const { return editableParent().map(editableTransform().position); }
void Viewport::applyEditableTransform(const Transform &transform) {
    if (gizmoTarget_) {gizmoTarget_=transform;emit gizmoTargetEdited(transform);update();return;}
    if (cropEditing_ && mode_==TransformMode::Scale && dragging_) {
        // Scaling a crop changes its size, not its scale: the factor the drag produced goes
        // into radius X / Z, width / depth and height, measured from where the drag began.
        CropVolume crop = dragStartCrop_;
        auto factor = [&](int axis) { return dragStart_.scale[axis] ? transform.scale[axis]/dragStart_.scale[axis] : 1.0f; };
        auto scaled = [](float value,float f) { return std::clamp(value*f,0.0001f,1e6f); };
        crop.height = scaled(crop.height,factor(1));
        if (crop.shape==CropShape::Box) { crop.width = scaled(crop.width,factor(0)); crop.depth = scaled(crop.depth,factor(2)); }
        else { crop.radius = scaled(crop.radius,factor(0)); crop.radiusZ = scaled(crop.radiusZ,factor(2)); }
        crop.transform = transform; crop.transform.scale = dragStart_.scale;
        crop_ = crop; emit cropEdited(crop_);
    } else if (cropEditing_) { crop_.transform = transform; emit cropEdited(crop_); }
    else { transform_ = transform; emit transformEdited(transform); }
    update();
}
void Viewport::setCrop(const CropVolume &crop) { crop_ = crop; visibleSplatsDirty_=true; selfShadowGeometryDirty_=true; if (cpuFiltered_) frameDirty_=true; update(); }
// The same QVector data is the same stack: the viewport holds a reference to it, so any
// edit of the caller's copy detaches that copy and arrives here as different data.
void Viewport::setModifiers(const QVector<Modifier> &modifiers) {
    if (modifierStack_ && modifiers_.size()==modifiers.size() && modifiers_.constData()==modifiers.constData()) return;
    modifiers_=modifiers;modifierStack_=true;compiledModifiers_.reset();visibleSplatsDirty_=true;selfShadowGeometryDirty_=selfShadowMaskDirty_=true;if (cpuFiltered_) frameDirty_=true;update();
}
void Viewport::setCropEditing(bool enabled) {
    if (cropEditing_==enabled) return;
    cancelManipulation(); cropEditing_ = enabled; hoverHandle_ = -1; update();
}
QVector3D Viewport::axisDirection(int axis) const {
    QVector3D direction; direction[axis] = 1;
    if (coordinateSpace(mode_)==CoordinateSpace::Global) return direction;
    return editableParent().mapVector(editableTransform().rotationMatrix().mapVector(direction)).normalized();
}
float Viewport::gizmoLength() const {
    const float depth = camera_.orthographic ? camera_.distance : -viewMatrix().map(editablePivot()).z();
    // The Move gizmo is half as large again, arrows and plane squares alike.
    const float pixels = mode_==TransformMode::Move ? 138 : 92;
    return depth <= 0 ? 0 : 2*depth*std::tan(qDegreesToRadians(22.5f))*pixels/std::max(1,height());
}
bool Viewport::projectPoint(const QVector3D &world, QPointF *screen) const {
    const QVector4D clip = projectionMatrix()*viewMatrix()*QVector4D(world,1);
    if (clip.w() <= 0.00001f || clip.z() < -clip.w() || clip.z() > clip.w()) return false;
    *screen = QPointF((clip.x()/clip.w()+1)*width()*0.5,(1-clip.y()/clip.w())*height()*0.5);
    return true;
}
void Viewport::mouseRay(const QPointF &screen, QVector3D *origin, QVector3D *direction) const {
    const auto inverse = (projectionMatrix()*viewMatrix()).inverted();
    const float x = float(screen.x()*2/std::max(1,width())-1), y = float(1-screen.y()*2/std::max(1,height()));
    const QVector3D near = (inverse*QVector4D(x,y,-1,1)).toVector3DAffine();
    const QVector3D far = (inverse*QVector4D(x,y,1,1)).toVector3DAffine();
    *origin = near; *direction = (far-near).normalized();
}
bool Viewport::axisParameter(const QPointF &screen, const QVector3D &pivot, const QVector3D &axis, float *parameter) const {
    QVector3D origin,direction; mouseRay(screen,&origin,&direction);
    const float dot = QVector3D::dotProduct(axis,direction), denominator = 1-dot*dot;
    if (denominator < 0.01f) return false;
    const QVector3D offset = origin-pivot;
    *parameter = (QVector3D::dotProduct(axis,offset)-dot*QVector3D::dotProduct(direction,offset))/denominator;
    return std::isfinite(*parameter);
}
bool Viewport::planePoint(const QPointF &screen, const QVector3D &pivot, const QVector3D &normal, QVector3D *point) const {
    QVector3D origin,direction; mouseRay(screen,&origin,&direction);
    const float denominator = QVector3D::dotProduct(direction,normal);
    if (std::abs(denominator)<0.0001f) return false;
    const float t = QVector3D::dotProduct(pivot-origin,normal)/denominator;
    if (t<0 || !std::isfinite(t)) return false;
    *point = origin+direction*t; return true;
}
static void planeBasis(const QVector3D &axis, QVector3D *u, QVector3D *v) {
    const QVector3D reference = std::abs(axis.y())<0.9f ? QVector3D(0,1,0) : QVector3D(1,0,0);
    *u = QVector3D::crossProduct(axis,reference).normalized(); *v = QVector3D::crossProduct(axis,*u).normalized();
}
static double segmentDistance(const QPointF &point, const QPointF &a, const QPointF &b) {
    const QPointF delta = b-a; const double lengthSquared = QPointF::dotProduct(delta,delta);
    const double t = lengthSquared>1e-8 ? std::clamp(QPointF::dotProduct(point-a,delta)/lengthSquared,0.0,1.0) : 0;
    return QLineF(point,a+delta*t).length();
}
int Viewport::pickHandle(const QPointF &screen) const {
    if (mode_==TransformMode::None || !frame_ || gizmoLength()<=0) return -1;
    const float length = gizmoLength(); const QVector3D pivot = editablePivot();
    QPointF center;
    if (!projectPoint(pivot,&center)) return -1;
    if (mode_!=TransformMode::Rotate && QLineF(screen,center).length()<9) return 3;
    // Move also has a square for each pair of axes, handle 4 + the axis it is normal to.
    if (mode_==TransformMode::Move) for (int normal=0; normal<3; ++normal) {
        QPolygonF square;bool visible=true;
        for (const auto &corner : planeHandle(normal,pivot,length)) {QPointF p;visible=visible && projectPoint(corner,&p);square << p;}
        if (visible && square.containsPoint(screen,Qt::OddEvenFill)) return 4+normal;
    }
    double bestDistance = 9; int best = -1;
    for (int axis=0; axis<3; ++axis) {
        const auto direction = axisDirection(axis);
        if (mode_==TransformMode::Rotate) {
            QVector3D u,v; planeBasis(direction,&u,&v);
            for (int i=0; i<96; ++i) {
                const float a = float(i)*float(2*M_PI/96), b = float(i+1)*float(2*M_PI/96);
                QPointF p0,p1;
                if (!projectPoint(pivot+(u*std::cos(a)+v*std::sin(a))*length,&p0) ||
                    !projectPoint(pivot+(u*std::cos(b)+v*std::sin(b))*length,&p1)) continue;
                const double distance = segmentDistance(screen,p0,p1);
                if (distance < bestDistance) { bestDistance = distance; best = axis; }
            }
        } else {
            QPointF start,end;
            if (!projectPoint(pivot+direction*length*0.18f,&start) || !projectPoint(pivot+direction*length,&end)) continue;
            const double distance = segmentDistance(screen,start,end);
            if (distance<bestDistance) { bestDistance = distance; best = axis; }
        }
    }
    return best;
}
// The square for moving in the plane normal to `normal`: from a quarter to nearly half of
// the gizmo along both of the other axes, clear of the arrows and of the centre box.
std::array<QVector3D,4> Viewport::planeHandle(int normal,const QVector3D &pivot,float length) const {
    const auto u = axisDirection((normal+1)%3)*length, v = axisDirection((normal+2)%3)*length;
    const float a = 0.25f, b = 0.45f;
    return {pivot+u*a+v*a,pivot+u*b+v*a,pivot+u*b+v*b,pivot+u*a+v*b};
}
void Viewport::drawGizmo(const QMatrix4x4 &viewProjection) {
    if (mode_==TransformMode::None || !frame_ || gizmoLength()<=0) return;
    struct Vertex { float p[3],c[3]; };
    std::vector<Vertex> lines,triangles;
    auto vertex = [](QVector3D p,QVector3D c) { return Vertex{{p.x(),p.y(),p.z()},{c.x(),c.y(),c.z()}}; };
    auto line = [&](QVector3D a,QVector3D b,QVector3D c) { lines.push_back(vertex(a,c)); lines.push_back(vertex(b,c)); };
    auto triangle = [&](QVector3D a,QVector3D b,QVector3D c,QVector3D colour) {
        triangles.push_back(vertex(a,colour)); triangles.push_back(vertex(b,colour)); triangles.push_back(vertex(c,colour));
    };
    const float length = gizmoLength(); const auto pivot = editablePivot();
    const QVector3D colours[] = {{0.95f,0.22f,0.22f},{0.3f,0.9f,0.3f},{0.25f,0.55f,1}};
    const int selected = dragging_ ? dragHandle_ : hoverHandle_;
    auto box = [&](QVector3D center,float radius,QVector3D colour) {
        QVector3D corners[8];
        for (int i=0; i<8; ++i) corners[i] = center+QVector3D((i&1)?radius:-radius,(i&2)?radius:-radius,(i&4)?radius:-radius);
        const int faces[][4] = {{0,1,3,2},{4,5,7,6},{0,1,5,4},{2,3,7,6},{0,2,6,4},{1,3,7,5}};
        for (const auto &f : faces) { triangle(corners[f[0]],corners[f[1]],corners[f[2]],colour); triangle(corners[f[0]],corners[f[2]],corners[f[3]],colour); }
    };
    for (int axis=0; axis<3; ++axis) {
        const auto direction = axisDirection(axis);
        const QVector3D colour = selected==axis ? QVector3D(1,0.85f,0.15f) : colours[axis];
        QVector3D u,v; planeBasis(direction,&u,&v);
        if (mode_==TransformMode::Rotate) {
            for (int i=0; i<96; ++i) {
                const float a = float(i)*float(2*M_PI/96), b = float(i+1)*float(2*M_PI/96);
                line(pivot+(u*std::cos(a)+v*std::sin(a))*length,pivot+(u*std::cos(b)+v*std::sin(b))*length,colour);
            }
        } else {
            line(pivot,pivot+direction*length,colour);
            if (mode_==TransformMode::Scale) box(pivot+direction*length,length*0.055f,colour);
            else for (int i=0; i<16; ++i) {
                const float a = float(i)*float(2*M_PI/16), b = float(i+1)*float(2*M_PI/16);
                // The head is 70% of the gizmo's former proportion now that the Move gizmo grew.
                const auto base = pivot+direction*length*0.86f;
                triangle(pivot+direction*length,base+(u*std::cos(a)+v*std::sin(a))*length*0.0385f,
                    base+(u*std::cos(b)+v*std::sin(b))*length*0.0385f,colour);
            }
        }
    }
    if (mode_!=TransformMode::Rotate) box(pivot,length*0.055f,selected==3 ? QVector3D(1,0.85f,0.15f) : QVector3D(0.9f,0.9f,0.9f));
    if (mode_==TransformMode::Move) for (int normal=0; normal<3; ++normal) {
        // Coloured by the axis it is normal to, a little darker than the arrows; outlined so
        // the square reads against splats of the same colour.
        const auto q = planeHandle(normal,pivot,length);
        const QVector3D colour = selected==4+normal ? QVector3D(1,0.85f,0.15f) : colours[normal]*0.7f;
        triangle(q[0],q[1],q[2],colour); triangle(q[0],q[2],q[3],colour);
        for (int i=0; i<4; ++i) line(q[i],q[(i+1)%4],selected==4+normal ? QVector3D(1,0.85f,0.15f) : colours[normal]);
    }
    glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND);
    gridShader_->bind(); gridShader_->setUniformValue("mvp",viewProjection);
    glBindVertexArray(gizmoVao_); glBindBuffer(GL_ARRAY_BUFFER,gizmoBuffer_);
    const size_t lineCount = lines.size(); lines.insert(lines.end(),triangles.begin(),triangles.end());
    glBufferData(GL_ARRAY_BUFFER,GLsizeiptr(lines.size()*sizeof(Vertex)),lines.data(),GL_STREAM_DRAW);
    glDrawArrays(GL_LINES,0,GLsizei(lineCount)); glDrawArrays(GL_TRIANGLES,GLint(lineCount),GLsizei(triangles.size()));
    gridShader_->release();
}
void Viewport::beginManipulation(int handle,const QPointF &screen) {
    dragging_ = true; ignoreLeftUntilRelease_ = false; dragHandle_ = handle; dragStart_ = editableTransform(); dragStartCrop_ = crop_;
    dragScreenStart_ = screen; dragPivot_ = editablePivot(); dragLength_ = gizmoLength(); dragRotationAngle_ = 0;
    if (handle<3) {
        dragAxis_ = axisDirection(handle);
        QPointF center,end; projectPoint(dragPivot_,&center); projectPoint(dragPivot_+dragAxis_*dragLength_,&end); dragScreenAxis_ = end-center;
        if (mode_==TransformMode::Rotate) {
            QVector3D point; dragConstraintValid_ = planePoint(screen,dragPivot_,dragAxis_,&point) && (point-dragPivot_).lengthSquared()>1e-12f;
            if (dragConstraintValid_) dragRotationVector_ = (point-dragPivot_).normalized();
        } else dragConstraintValid_ = axisParameter(screen,dragPivot_,dragAxis_,&dragParameter_);
    } else {
        dragPlaneNormal_ = handle>=4 ? axisDirection(handle-4) : viewMatrix().inverted().mapVector({0,0,1}).normalized();
        dragConstraintValid_ = planePoint(screen,dragPivot_,dragPlaneNormal_,&dragPlaneStart_);
    }
    setCursor(Qt::CrossCursor); update();
}
void Viewport::updateManipulation(const QPointF &screen) {
    Transform result = dragStart_;
    if (mode_==TransformMode::Rotate) {
        if (dragConstraintValid_) {
            QVector3D point;
            if (!planePoint(screen,dragPivot_,dragAxis_,&point) || (point-dragPivot_).lengthSquared()<1e-12f) return;
            const auto vector = (point-dragPivot_).normalized();
            dragRotationAngle_ += qRadiansToDegrees(std::atan2(QVector3D::dotProduct(dragAxis_,QVector3D::crossProduct(dragRotationVector_,vector)),QVector3D::dotProduct(dragRotationVector_,vector)));
            dragRotationVector_ = vector;
        } else dragRotationAngle_ = float(screen.x()-dragScreenStart_.x()-screen.y()+dragScreenStart_.y())*0.5f;
        if (coordinateSpace(mode_)==CoordinateSpace::Local) result = dragStart_.rotatedLocal(dragHandle_,dragRotationAngle_);
        else { QMatrix4x4 delta; delta.rotate(dragRotationAngle_,dragAxis_); result = worldTransformed(dragStart_,delta); }
    } else if (dragHandle_>=3) {
        if (mode_==TransformMode::Move) {
            QVector3D point; if (!dragConstraintValid_ || !planePoint(screen,dragPivot_,dragPlaneNormal_,&point)) return;
            result.position += editableParent().inverted().mapVector(point-dragPlaneStart_);
        } else {
            const float factor = std::exp(std::clamp(float(screen.x()-dragScreenStart_.x()-screen.y()+dragScreenStart_.y())*0.01f,-12.0f,12.0f));
            result.scale *= factor;
        }
    } else {
        float distance = 0;
        if (dragConstraintValid_) {
            float parameter;
            if (!axisParameter(screen,dragPivot_,dragAxis_,&parameter)) return;
            distance = parameter-dragParameter_;
        } else {
            const double lengthSquared = QPointF::dotProduct(dragScreenAxis_,dragScreenAxis_);
            if (lengthSquared<1e-5) return;
            distance = float(QPointF::dotProduct(screen-dragScreenStart_,dragScreenAxis_)/lengthSquared)*dragLength_;
        }
        if (mode_==TransformMode::Move) result.position += editableParent().inverted().mapVector(dragAxis_*distance);
        else {
            const float factor = std::exp(std::clamp(distance/dragLength_*2,-12.0f,12.0f));
            if (coordinateSpace(mode_)==CoordinateSpace::Local) result.scale[dragHandle_] *= factor;
            else { QVector3D scale(1,1,1); scale[dragHandle_] = factor; QMatrix4x4 delta; delta.scale(scale); result = worldTransformed(dragStart_,delta); }
        }
    }
    for (int axis=0; axis<3; ++axis) {
        result.position[axis] = std::clamp(result.position[axis],-1e6f,1e6f);
        result.scale[axis] = std::clamp(result.scale[axis],0.0001f,10000.0f);
    }
    applyEditableTransform(result);
}
void Viewport::cancelManipulation() {
    if (!dragging_) return;
    dragging_ = false; ignoreLeftUntilRelease_ = true; applyEditableTransform(dragStart_);
}
void Viewport::resizeEvent(QResizeEvent *event) {
    QOpenGLWidget::resizeEvent(event); viewCube_->move(width()-viewCube_->width()-12,12); viewCube_->raise();
}
void Viewport::orbit(float yawDelta,float pitchDelta) {
    camera_.preset = ViewPreset::Free; camera_.orthographic = false;
    camera_.yaw = std::remainder(camera_.yaw+yawDelta,360.0f);
    camera_.pitch = std::clamp(camera_.pitch+pitchDelta,-89.0f,89.0f);
    viewCube_->setCamera(camera_); update();
}
void Viewport::setViewPreset(ViewPreset preset,bool orthographic) {
    focusTimer_.stop();orbitInertiaTimer_.stop();cancelManipulation(); camera_.preset = preset; camera_.orthographic = preset!=ViewPreset::Free && orthographic; camera_.roll = 0;
    camera_.pitch = 0;
    switch (preset) {
    case ViewPreset::Front: camera_.yaw = 0; break;
    case ViewPreset::Back: camera_.yaw = 180; break;
    case ViewPreset::Left: camera_.yaw = -90; break;
    case ViewPreset::Right: camera_.yaw = 90; break;
    case ViewPreset::Top: camera_.yaw = 0; camera_.pitch = 90; break;
    case ViewPreset::Bottom: camera_.yaw = 0; camera_.pitch = -90; break;
    case ViewPreset::Free: camera_.yaw = 25; camera_.pitch = 12; break;
    }
    viewCube_->setCamera(camera_); update(); emit cameraChanged();
}
bool Viewport::handleViewKey(int key,Qt::KeyboardModifiers modifiers) {
    if (!(modifiers & Qt::KeypadModifier) || (modifiers & (Qt::AltModifier | Qt::MetaModifier))) return false;
    focusTimer_.stop();
    switch (key) { // Preserve the physical numpad layout with Num Lock off.
    case Qt::Key_End: key = Qt::Key_1; break;
    case Qt::Key_Down: key = Qt::Key_2; break;
    case Qt::Key_PageDown: key = Qt::Key_3; break;
    case Qt::Key_Left: key = Qt::Key_4; break;
    case Qt::Key_Clear: key = Qt::Key_5; break;
    case Qt::Key_Right: key = Qt::Key_6; break;
    case Qt::Key_Home: key = Qt::Key_7; break;
    case Qt::Key_Up: key = Qt::Key_8; break;
    case Qt::Key_PageUp: key = Qt::Key_9; break;
    case Qt::Key_Insert: key = Qt::Key_0; break;
    default: break;
    }
    if (modifiers & Qt::ShiftModifier) {
        if ((key!=Qt::Key_4 && key!=Qt::Key_6) || (modifiers & Qt::ControlModifier)) return false;
        camera_.preset = ViewPreset::Free; camera_.orthographic = false; camera_.pitch = std::clamp(camera_.pitch,-89.0f,89.0f);
        camera_.roll = std::remainder(camera_.roll+(key==Qt::Key_4 ? -15 : 15),360.0f);
        viewCube_->setCamera(camera_); update(); emit cameraChanged(); return true;
    }
    const bool opposite = modifiers & Qt::ControlModifier;
    if (key==Qt::Key_1) { setViewPreset(opposite ? ViewPreset::Back : ViewPreset::Front); return true; }
    if (key==Qt::Key_3) { setViewPreset(opposite ? ViewPreset::Left : ViewPreset::Right); return true; }
    if (key==Qt::Key_7) { setViewPreset(opposite ? ViewPreset::Bottom : ViewPreset::Top); return true; }
    if (key==Qt::Key_5) {
        if (camera_.preset!=ViewPreset::Free) { cancelManipulation(); camera_.orthographic = !camera_.orthographic; viewCube_->setCamera(camera_); update(); emit cameraChanged(); }
        return true;
    }
    if (key==Qt::Key_9) {
        switch (camera_.preset) {
        case ViewPreset::Front: setViewPreset(ViewPreset::Back,camera_.orthographic); break;
        case ViewPreset::Back: setViewPreset(ViewPreset::Front,camera_.orthographic); break;
        case ViewPreset::Left: setViewPreset(ViewPreset::Right,camera_.orthographic); break;
        case ViewPreset::Right: setViewPreset(ViewPreset::Left,camera_.orthographic); break;
        case ViewPreset::Top: setViewPreset(ViewPreset::Bottom,camera_.orthographic); break;
        case ViewPreset::Bottom: setViewPreset(ViewPreset::Top,camera_.orthographic); break;
        case ViewPreset::Free: orbit(180,-2*camera_.pitch); emit cameraChanged(); break;
        }
        return true;
    }
    if (key==Qt::Key_2 || key==Qt::Key_4 || key==Qt::Key_6 || key==Qt::Key_8) {
        if (opposite) {
            const float x = key==Qt::Key_4 ? -1 : key==Qt::Key_6 ? 1 : 0;
            const float y = key==Qt::Key_2 ? -1 : key==Qt::Key_8 ? 1 : 0;
            camera_.target += viewMatrix().inverted().mapVector({x,y,0})*(camera_.distance*0.05f);
        } else orbit(key==Qt::Key_4 ? -15 : key==Qt::Key_6 ? 15 : 0,key==Qt::Key_2 ? -15 : key==Qt::Key_8 ? 15 : 0);
        update(); emit cameraChanged(); return true;
    }
    if (key==Qt::Key_Plus || key==Qt::Key_Minus) {
        camera_.distance = std::clamp(camera_.distance*(key==Qt::Key_Plus ? 0.85f : 1.0f/0.85f),0.001f,1e7f);
        update(); emit cameraChanged(); return true;
    }
    if (key==Qt::Key_Period || key==Qt::Key_Comma || key==Qt::Key_Delete) { emit frameRequested(); return true; }
    if (key==Qt::Key_0) { setViewPreset(ViewPreset::Free); return true; }
    return false;
}
void Viewport::drawCrop(const QMatrix4x4 &viewProjection, bool always) {
    if (!cropEditing_ && !(always && crop_.enabled)) return;
    struct Vertex { float p[3],c[3]; }; std::vector<Vertex> lines;
    const auto m = crop_.transform.matrix();
    auto line = [&](QVector3D a,QVector3D b) {
        // Keep in the interface's green, Remove in its red.
        const QVector3D colour = crop_.remove ? QVector3D(240.f/255,60.f/255,90.f/255) : QVector3D(65.f/255,176.f/255,24.f/255);
        for (const auto &point : {a,b}) { const auto p = m.map(point); lines.push_back({{p.x(),p.y(),p.z()},{colour.x(),colour.y(),colour.z()}}); }
    };
    if (crop_.shape==CropShape::Box) {
        QVector3D corners[8];
        for (int i=0; i<8; ++i) corners[i] = QVector3D((i&1)?crop_.width*0.5f:-crop_.width*0.5f,(i&2)?crop_.height:0.0f,(i&4)?crop_.depth*0.5f:-crop_.depth*0.5f);
        for (int i=0; i<8; ++i) for (int bit : {1,2,4}) if (!(i&bit)) line(corners[i],corners[i|bit]);
    } else for (int i=0; i<96; ++i) {
        const float a = float(i)*float(2*M_PI/96), b = float(i+1)*float(2*M_PI/96);
        const float x = crop_.radius*std::cos(a), z = crop_.radiusZ*std::sin(a);
        for (float y : {0.0f,crop_.height}) line({x,y,z},{crop_.radius*std::cos(b),y,crop_.radiusZ*std::sin(b)});
        if (i%8==0) line({x,0,z},{x,crop_.height,z});
    }
    glDisable(GL_DEPTH_TEST); glDisable(GL_BLEND); gridShader_->bind(); gridShader_->setUniformValue("mvp",viewProjection);
    glBindVertexArray(gizmoVao_); glBindBuffer(GL_ARRAY_BUFFER,gizmoBuffer_);
    glBufferData(GL_ARRAY_BUFFER,GLsizeiptr(lines.size()*sizeof(Vertex)),lines.data(),GL_STREAM_DRAW);
    glDrawArrays(GL_LINES,0,GLsizei(lines.size())); gridShader_->release();
}

QJsonObject Viewport::samplePoints(int limit, bool includeRemoved) const {
    if (!frame_) throw std::runtime_error("No decoded frame available.");
    if (limit<1 || limit>2000) throw std::runtime_error("limit must be between 1 and 2000.");
    const auto model=transform_.matrix();
    auto stack=modifiers_;if (!modifierStack_) {Modifier m;m.crop=crop_;stack={m};}
    const CompiledModifiers modifiers(stack);
    size_t visible=0;std::vector<const PointVertex *> kept;kept.reserve(frame_->points.size());
    for (const auto &p:frame_->points) {
        const bool keep=keepsPreviewPoint(p,model,modifiers,frame_->greensApplied,cropEditing_ && crop_.showRemovedInRed);
        if (keep) ++visible;
        if (keep || includeRemoved) kept.push_back(&p);
    }
    const size_t count=std::min(size_t(limit),kept.size());QJsonArray points;
    for (size_t i=0;i<count;++i) {
        const auto &p=*kept[i*kept.size()/count];const auto world=model.map({p.position[0],p.position[1],p.position[2]});
        points.append(QJsonObject{{"record",double(p.id)},{"position",QJsonArray{world.x(),world.y(),world.z()}},
            {"colour",QJsonArray{p.color[0],p.color[1],p.color[2]}},{"modifier_visible",p.modifierVisibility>=.5f}});
    }
    return {{"chunk",int(frame_->chunkIndex)},{"visible_points",double(visible)},
        {"active_points",double(frame_->points.size())},{"points",points}};
}

QImage Viewport::sheetImage(const Camera &camera, bool splats, bool showRemoved, bool cropOutline) {
    const Camera shown=camera_;const bool shownSplats=splats_;
    camera_=camera;if (splats_!=splats) {splats_=splats;splatsDirty_=frameDirty_=true;}
    sheetCapture_=true;sheetShowRemoved_=showRemoved;sheetCrop_=cropOutline;
    const QImage image=grabFramebuffer();
    sheetCapture_=sheetShowRemoved_=sheetCrop_=false;
    camera_=shown;if (splats_!=shownSplats) {splats_=shownSplats;splatsDirty_=frameDirty_=true;}
    sortedSerial_=0; // the next paint sorts for the user's own camera again
    update();return image;
}
bool Viewport::visibleExtent(QVector3D *minimum, QVector3D *maximum, float trim) const {
    if (!frame_) return false;
    const auto model=transform_.matrix();
    auto stack=modifiers_;if (!modifierStack_) {Modifier m;m.crop=crop_;stack={m};}
    const CompiledModifiers modifiers(stack);
    std::array<std::vector<float>,3> axes;
    for (const auto &p:frame_->points) {
        if (!keepsPreviewPoint(p,model,modifiers,frame_->greensApplied)) continue;
        const auto world=model.map(QVector3D(p.position[0],p.position[1],p.position[2]));
        if (!std::isfinite(world.x()) || !std::isfinite(world.y()) || !std::isfinite(world.z())) continue;
        for (int a=0;a<3;++a) axes[a].push_back(world[a]);
    }
    if (axes[0].empty()) return false;
    const size_t cut=size_t(float(axes[0].size())*std::clamp(trim,0.f,0.4f));
    for (int a=0;a<3;++a) {
        auto &v=axes[a];
        std::nth_element(v.begin(),v.begin()+cut,v.end());(*minimum)[a]=v[cut];
        std::nth_element(v.begin(),v.end()-1-cut,v.end());(*maximum)[a]=v[v.size()-1-cut];
    }
    return true;
}

// ---- Lighting: the PGS editor's lights, mesh and gizmo target (enableLighting).
void Viewport::enableLighting() {
    if (lighting_) return;
    lighting_=true;
    // Shaders already built have none of it: they are built again with it on the next paint.
    if (initialized_) {cleanup();if (context()) {makeCurrent();initializeGL();doneCurrent();}}
    update();
}
void Viewport::setLights(const QVector<ViewLight> &lights,float selfIllumination) {
    bool changed=lights.size()!=lights_.size();
    for (int i=0;!changed && i<lights.size();++i) changed=lights[i].enabled!=lights_[i].enabled || lights[i].directional!=lights_[i].directional || lights[i].position!=lights_[i].position || lights[i].direction!=lights_[i].direction || lights[i].intensity!=lights_[i].intensity;
    if (changed) selfShadowMaskDirty_=true;
    lights_=lights;selfIllumination_=std::clamp(selfIllumination,0.f,1.f);update();
}
void Viewport::setSelfShadows(bool enabled) {if (selfShadows_==enabled) return;selfShadows_=enabled;selfShadowMaskDirty_=true;update();}
void Viewport::updateSelfShadows(const QMatrix4x4 &model,const CompiledModifiers &modifiers,const RenderFrame *geometry,bool packed) {
    if (!selfShadows_ || !lit() || selfIllumination_>=1.f || !geometry || geometry->records.empty()) return;
    // The sort worker may still be displaying the previous frame, then swap to
    // the new order between setFrame calls. Match the BVH to the actual draw.
    const quint64 serial=packed ? drawnPackedSerial_ : frameSerial_;
    if (selfShadowSerial_!=serial || selfShadowModel_!=model) selfShadowGeometryDirty_=selfShadowMaskDirty_=true;
    if (!selfShadowScene_) {selfShadowScene_=std::make_unique<SplatSelfShadow>();selfShadowGeometryDirty_=selfShadowMaskDirty_=true;}
    if (!selfShadowGeometryDirty_ && selfShadowMaskValid_) {selfShadowMaskDirty_=false;return;}
    if (selfShadowGeometryDirty_) {selfShadowScene_->build(*geometry,model,modifiers);selfShadowGeometryDirty_=false;selfShadowMaskDirty_=true;selfShadowModel_=model;selfShadowSerial_=serial;}
    if (!selfShadowMaskDirty_) return;
    auto &nodes=shadowNodeUpload_,&primitives=shadowPrimitiveUpload_;
    selfShadowScene_->gpuBuffers(nodes,primitives);selfShadowNodes_=int(nodes.size()/8);selfShadowExtent_=selfShadowScene_->extent();
    GLint maximum=0;glGetIntegerv(GL_MAX_TEXTURE_BUFFER_SIZE,&maximum);selfShadowMaskValid_=!nodes.empty() && nodes.size()/4<=size_t(maximum) && primitives.size()/4<=size_t(maximum);
    if (selfShadowMaskValid_) {
        glBindBuffer(GL_TEXTURE_BUFFER,selfShadowBuffer_);glBufferData(GL_TEXTURE_BUFFER,GLsizeiptr(nodes.size()*sizeof(float)),nodes.data(),GL_STREAM_DRAW);
        glActiveTexture(packed ? GL_TEXTURE19 : GL_TEXTURE5);glBindTexture(GL_TEXTURE_BUFFER,selfShadowTexture_);glTexBuffer(GL_TEXTURE_BUFFER,GL_RGBA32F,selfShadowBuffer_);glActiveTexture(GL_TEXTURE0);
        glBindBuffer(GL_TEXTURE_BUFFER,selfShadowPrimitiveBuffer_);glBufferData(GL_TEXTURE_BUFFER,GLsizeiptr(primitives.size()*sizeof(float)),primitives.data(),GL_STREAM_DRAW);
        glActiveTexture(packed ? GL_TEXTURE20 : GL_TEXTURE6);glBindTexture(GL_TEXTURE_BUFFER,selfShadowPrimitiveTexture_);glTexBuffer(GL_TEXTURE_BUFFER,GL_RGBA32F,selfShadowPrimitiveBuffer_);glActiveTexture(GL_TEXTURE0);
    }
    selfShadowMaskDirty_=false;
}
bool Viewport::lit() const {
    return lighting_ && std::any_of(lights_.cbegin(),lights_.cend(),[](const ViewLight &l) {return l.enabled;});
}
void Viewport::setLightUniforms(QOpenGLShaderProgram *shader,const QMatrix4x4 &model,bool packed,const QMatrix4x4 &fromRecord) {
    QVector4D position[8],colour[8];int count=0;
    for (const auto &l:lights_) {
        if (!l.enabled || count==8) continue;
        const QVector3D way=l.direction.lengthSquared()>1e-12f ? l.direction.normalized() : QVector3D(0,-1,0);
        position[count]=l.directional ? QVector4D(way,1) : QVector4D(l.position,0);
        // The colour as picked is sRGB, as a colour dialog shows it; the light is linear, as
        // Unreal takes a light's colour. Used as they are, a picked deep blue lights a pale one.
        auto linear=[](float c) {c=std::clamp(c,0.f,1.f);return c<=0.04045f ? c/12.92f : std::pow((c+0.055f)/1.055f,2.4f);};
        const QVector3D tint(linear(l.colour.x()),linear(l.colour.y()),linear(l.colour.z()));
        colour[count]=QVector4D(tint*std::max(0.f,l.intensity),l.directional ? 0.f : std::max(0.f,l.range));++count;
    }
    shader->setUniformValue("lightCount",count);
    shader->setUniformValueArray("lightPosition",position,8);shader->setUniformValueArray("lightColour",colour,8);
    shader->setUniformValue("selfIllumination",selfIllumination_);
    if (shader->uniformLocation("useSelfShadows")>=0) {
        shader->setUniformValue("useSelfShadows",selfShadows_ && selfShadowMaskValid_ && selfIllumination_<1.f);
        shader->setUniformValue("selfShadowNodes",packed ? 19 : 5);shader->setUniformValue("selfShadowSplats",packed ? 20 : 6);shader->setUniformValue("selfShadowNodeCount",selfShadowNodes_);
        const auto geometryModel=selfShadowScene_ ? selfShadowModel_ : model;
        shader->setUniformValue("shadowToCapture",geometryModel.inverted());shader->setUniformValue("shadowFromRecord",fromRecord);shader->setUniformValue("shadowBias",std::clamp(geometryModel.mapVector(selfShadowExtent_).length()*.0015f,.002f,.02f));
        glActiveTexture(packed ? GL_TEXTURE19 : GL_TEXTURE5);glBindTexture(GL_TEXTURE_BUFFER,selfShadowTexture_);glActiveTexture(packed ? GL_TEXTURE20 : GL_TEXTURE6);glBindTexture(GL_TEXTURE_BUFFER,selfShadowPrimitiveTexture_);glActiveTexture(GL_TEXTURE0);
    }
}
void Viewport::setGizmoTarget(const std::optional<Transform> &target) {
    gizmoTarget_=target;
    if (!target && !dragging_) hoverHandle_=-1;
    update();
}
void Viewport::setMesh(std::shared_ptr<const ViewMesh> mesh) {mesh_=std::move(mesh);meshDirty_=true;update();}
void Viewport::meshGeometryChanged() {meshGeometryDirty_=true;update();}
void Viewport::meshTextureChanged(const QRect &texels) {
    if (texels.isNull()) meshTextureAllDirty_=true; else meshTexelsDirty_.push_back(texels);
    update();
}
void Viewport::setPaintBrush(float radius,float strength,float hardness,bool opposite) {
    paintRadius_=radius;paintStrength_=strength;paintHardness_=hardness;paintOpposite_=opposite;update();
}
// The brush and its hint, as T4DEditor draws them.
void Viewport::drawPaintBrush(QPainter &painter) {
    painter.setRenderHint(QPainter::Antialiasing);
    const Qt::KeyboardModifiers held = QGuiApplication::queryKeyboardModifiers();
    const QColor colour(255,255,255);
    if (paintOver_ && paintDrag_!=2 && paintDrag_!=3) {
        const float px = paintRadius_/std::max(1e-9f,pixelSizeAt(paintHoverPoint_));
        // The falloff: full strength inside the hardness circle, fading out to the edge; the fill
        // as dense as the strength.
        if (px>2) {
            const double hard = std::clamp(double(paintHardness_),0.0,1.0);
            QColor fill = colour; fill.setAlpha(int(18+52*std::clamp(paintStrength_,0.f,1.f)));
            QColor clear = fill; clear.setAlpha(0);
            QRadialGradient falloff(hover_,px); falloff.setColorAt(0,fill); falloff.setColorAt(hard,fill); falloff.setColorAt(1,clear);
            painter.setPen(Qt::NoPen); painter.setBrush(falloff); painter.drawEllipse(hover_,px,px);
            painter.setBrush(Qt::NoBrush);
            QColor ring = colour; ring.setAlpha(held & Qt::AltModifier ? 255 : 150);
            painter.setPen(QPen(ring,held & Qt::AltModifier ? 1.4 : 1,Qt::DashLine)); painter.drawEllipse(hover_,px*hard,px*hard);
        }
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(QColor(0,0,0,120),3)); painter.drawEllipse(hover_,px,px);
        painter.setPen(QPen(colour,held & Qt::ControlModifier ? 2.2 : 1.5)); painter.drawEllipse(hover_,px,px); painter.drawEllipse(hover_,1.5,1.5);
        // While Ctrl, Alt or Shift is held the wheel changes radius, hardness or strength: their
        // values under the brush, the one changing lit.
        if (held & (Qt::ControlModifier|Qt::AltModifier|Qt::ShiftModifier)) {
            struct Value { QString text; bool changing; };
            const std::vector<Value> values{{tr("Radius %1 cm").arg(double(paintRadius_)*100,0,'f',1),bool(held & Qt::ControlModifier)},
                                            {tr("Hardness %1 %").arg(std::lround(paintHardness_*100)),bool(held & Qt::AltModifier)},
                                            {tr("Strength %1 %").arg(std::lround(paintStrength_*100)),bool(held & Qt::ShiftModifier)}};
            QFont font("Segoe UI",8); QFont bold=font; bold.setBold(true);
            const QFontMetricsF metrics(font),boldMetrics(bold);
            const double gap=10; double width=12-gap;
            for (const Value &v:values) width+=(v.changing ? boldMetrics : metrics).horizontalAdvance(v.text)+gap;
            const QRectF box(hover_.x()-width/2,hover_.y()+px+8,width,metrics.height()+6);
            QColor back=EditorTheme::panel(); back.setAlpha(215);
            painter.setPen(QPen(EditorTheme::panelBorder(),1)); painter.setBrush(back); painter.drawRoundedRect(box,4,4);
            double x=box.left()+6;
            for (const Value &v:values) {
                painter.setFont(v.changing ? bold : font); painter.setPen(v.changing ? EditorTheme::accent() : EditorTheme::mutedText());
                const double w=(v.changing ? boldMetrics : metrics).horizontalAdvance(v.text);
                painter.drawText(QRectF(x,box.top(),w+1,box.height()),Qt::AlignVCenter|Qt::AlignLeft,v.text); x+=w+gap;
            }
        }
    }
    if (paintHint_.isEmpty()) return;
    // The tool's controls in a card at the bottom left, one per line.
    const QStringList lines = paintHint_.split(QStringLiteral(" · "));
    const QFont font("Segoe UI",9); painter.setFont(font);
    const QFontMetricsF metrics(font);
    double textWidth=0; for (const QString &line:lines) textWidth=std::max(textWidth,metrics.horizontalAdvance(line));
    const double lineHeight=metrics.height()+2;
    const QRectF card(10,height()-12-lines.size()*lineHeight-12,std::min(textWidth+24,width()-20.0),lines.size()*lineHeight+12);
    QColor fill=EditorTheme::panel(); fill.setAlpha(205);
    painter.setPen(QPen(EditorTheme::panelBorder(),1)); painter.setBrush(fill);
    painter.drawRoundedRect(card,EditorTheme::controlRadius,EditorTheme::controlRadius);
    painter.setPen(EditorTheme::mutedText());
    for (int i=0;i<lines.size();++i)
        painter.drawText(QRectF(card.left()+12,card.top()+6+i*lineHeight,card.width()-24,lineHeight),Qt::AlignLeft|Qt::AlignVCenter,metrics.elidedText(lines[i],Qt::ElideRight,card.width()-24));
}
void Viewport::captureRay(const QPointF &screen,QVector3D *origin,QVector3D *direction) const {
    QVector3D o,d;mouseRay(screen,&o,&d);
    const QMatrix4x4 toCapture=transform_.matrix().inverted();
    *origin=toCapture.map(o);*direction=toCapture.mapVector(d).normalized();
}
float Viewport::pixelSizeAt(const QVector3D &capturePoint) const {
    const QVector3D world=transform_.matrix().map(capturePoint);
    const QMatrix4x4 view=viewMatrix();
    const float halfHeight=camera_.orthographic && camera_.preset!=ViewPreset::Free ? camera_.distance*std::tan(qDegreesToRadians(22.5f))
                                                                                    : std::max(1e-6f,-view.map(world).z())*std::tan(qDegreesToRadians(22.5f));
    const float scale=std::cbrt(std::abs(transform_.matrix().determinant()));
    return 2*halfHeight/std::max(1,height())/std::max(1e-12f,scale);
}
void Viewport::setDrawMesh(bool draw) {drawMesh_=draw;update();}
void Viewport::setDrawSplats(bool draw) {drawSplats_=draw;update();}
void Viewport::setMeshTextured(bool textured) {meshShowsTexture_=textured;update();}
void Viewport::setMeshShapeLight(bool on) {meshShapeLight_=on;update();}
void Viewport::drawMesh(const QMatrix4x4 &projection,const QMatrix4x4 &view,const QMatrix4x4 &model) {
    if (!meshShader_) return;
    if (meshDirty_) {
        glBindVertexArray(meshVao_);
        glBindBuffer(GL_ARRAY_BUFFER,meshVertexBuffer_);glBufferData(GL_ARRAY_BUFFER,GLsizeiptr(mesh_->vertices.size()*sizeof(float)),mesh_->vertices.data(),GL_STATIC_DRAW);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,meshIndexBuffer_);glBufferData(GL_ELEMENT_ARRAY_BUFFER,GLsizeiptr(mesh_->indices.size()*sizeof(uint32_t)),mesh_->indices.data(),GL_STATIC_DRAW);
        glBindVertexArray(0);meshIndices_=GLsizei(mesh_->indices.size());
        meshTextured_=!mesh_->albedo.isNull();
        if (meshTextured_) {
            const QImage image=mesh_->albedo.convertToFormat(QImage::Format_RGBA8888).mirrored();
            glActiveTexture(GL_TEXTURE0);glBindTexture(GL_TEXTURE_2D,meshTexture_);
            glPixelStorei(GL_UNPACK_ALIGNMENT,4);
            glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,image.width(),image.height(),0,GL_RGBA,GL_UNSIGNED_BYTE,image.constBits());
            glGenerateMipmap(GL_TEXTURE_2D);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR_MIPMAP_LINEAR);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        }
        meshDirty_=false;meshGeometryDirty_=false;meshTexelsDirty_.clear();meshTextureAllDirty_=false;
    }
    if (meshTextured_ && (meshTextureAllDirty_ || !meshTexelsDirty_.empty()) && !mesh_->albedo.isNull()) {
        // Painted texels: those rectangles again (rows flipped, as the whole image is uploaded), then the mipmaps.
        const QImage &albedo=mesh_->albedo;
        glActiveTexture(GL_TEXTURE0);glBindTexture(GL_TEXTURE_2D,meshTexture_);glPixelStorei(GL_UNPACK_ALIGNMENT,4);
        if (meshTextureAllDirty_) meshTexelsDirty_={albedo.rect()};
        for (const QRect &r:meshTexelsDirty_) {
            const QRect at=r.intersected(albedo.rect());if (at.isEmpty()) continue;
            const QImage piece=albedo.copy(at).convertToFormat(QImage::Format_RGBA8888).mirrored();
            glTexSubImage2D(GL_TEXTURE_2D,0,at.left(),albedo.height()-at.bottom()-1,at.width(),at.height(),GL_RGBA,GL_UNSIGNED_BYTE,piece.constBits());
        }
        glGenerateMipmap(GL_TEXTURE_2D);
        meshTexelsDirty_.clear();meshTextureAllDirty_=false;
    }
    if (meshGeometryDirty_) {
        // Moved vertices, or triangles gone: the buffers again, the texture as it is.
        glBindVertexArray(meshVao_);
        glBindBuffer(GL_ARRAY_BUFFER,meshVertexBuffer_);glBufferData(GL_ARRAY_BUFFER,GLsizeiptr(mesh_->vertices.size()*sizeof(float)),mesh_->vertices.data(),GL_DYNAMIC_DRAW);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,meshIndexBuffer_);glBufferData(GL_ELEMENT_ARRAY_BUFFER,GLsizeiptr(mesh_->indices.size()*sizeof(uint32_t)),mesh_->indices.data(),GL_DYNAMIC_DRAW);
        glBindVertexArray(0);meshIndices_=GLsizei(mesh_->indices.size());meshGeometryDirty_=false;
    }
    glEnable(GL_DEPTH_TEST);glDepthMask(GL_TRUE);glDisable(GL_BLEND);
    meshShader_->bind();
    meshShader_->setUniformValue("meshNormalMatrix",model.normalMatrix());
    meshShader_->setUniformValue("model",model);meshShader_->setUniformValue("view",view);meshShader_->setUniformValue("projection",projection);
    meshShader_->setUniformValue("eye",view.inverted().map(QVector3D(0,0,0)));
    meshShader_->setUniformValue("textured",meshTextured_ && meshShowsTexture_);meshShader_->setUniformValue("albedo",0);
    meshShader_->setUniformValue("shapeLight",meshShapeLight_);
    meshShader_->setUniformValue("keyLight",view.inverted().mapVector(QVector3D(-0.35f,0.55f,0.75f).normalized()).normalized());
    setLightUniforms(meshShader_.get(),model);
    glActiveTexture(GL_TEXTURE0);glBindTexture(GL_TEXTURE_2D,meshTexture_);
    glBindVertexArray(meshVao_);glDrawElements(GL_TRIANGLES,meshIndices_,GL_UNSIGNED_INT,nullptr);glBindVertexArray(0);
    glBindTexture(GL_TEXTURE_2D,0);meshShader_->release();
}
void Viewport::setLightIcons(bool shown) {lightIcons_=shown;update();}
// Which lights' icons the splats hide, for this view and these lights; worked out again only
// when either changes (every frame while the lights turn).
const std::vector<bool> &Viewport::lightIconsHidden() const {
    QVector<QVector3D> positions;for (const auto &l:lights_) positions.append(l.position);
    const QMatrix4x4 view=viewMatrix(),viewProjection=projectionMatrix()*view;
    if (!(lightHiddenFrame_==frameSerial_ && lightHiddenView_==viewProjection && lightHiddenPositions_==positions && lightHiddenSplats_==splats_)) {
        std::vector<QVector3D> worlds(positions.begin(),positions.end());
        lightHidden_=drawSplats_ ? hiddenBySplats(worlds,transform_.matrix(),view,viewProjection) : std::vector<bool>(worlds.size(),false);
        lightHiddenFrame_=frameSerial_;lightHiddenView_=viewProjection;lightHiddenPositions_=positions;lightHiddenSplats_=splats_;
    }
    return lightHidden_;
}
int Viewport::lightAt(const QPointF &screen) const {
    int best=-1;double nearest=14*14;
    if (!lightIcons_) return -1;
    const auto &hidden=lightIconsHidden();
    for (int i=0;i<lights_.size();++i) {
        // A hidden icon cannot be clicked, unless it is the selected one, which stays drawn.
        if (i<int(hidden.size()) && hidden[size_t(i)] && !lights_[i].selected) continue;
        QPointF at;if (!projectPoint(lights_[i].position,&at)) continue;
        const QPointF d=at-screen;const double d2=d.x()*d.x()+d.y()*d.y();
        if (d2<nearest) {nearest=d2;best=i;}
    }
    return best;
}
// A light's icon where it is: a sun for a directional light, with a ray along the way its
// light travels, a bulb for a point light; in its colour, ringed while selected and hollow
// while it is off.
void Viewport::drawLightIcons(QPainter &painter) {
    if (!lightIcons_) return;
    painter.setRenderHint(QPainter::Antialiasing);
    const auto &hidden=lightIconsHidden();
    for (int i=0;i<lights_.size();++i) {
        const auto &l=lights_[i];
        // Behind the capture: not drawn, but the selected one, faint, so it is not lost.
        const bool behind=i<int(hidden.size()) && hidden[size_t(i)];
        if (behind && !l.selected) continue;
        painter.setOpacity(behind ? 0.35 : 1.0);
        QPointF at;if (!projectPoint(l.position,&at)) continue;
        const QColor ink=QColor::fromRgbF(std::clamp(l.colour.x(),0.f,1.f),std::clamp(l.colour.y(),0.f,1.f),std::clamp(l.colour.z(),0.f,1.f));
        const QColor shade=l.enabled ? ink : QColor(150,150,150);
        if (l.directional) {
            // The ray: a quarter of the view's distance along the light's way, at least.
            const QVector3D way=l.direction.lengthSquared()>1e-12f ? l.direction.normalized() : QVector3D(0,-1,0);
            QPointF end;
            if (projectPoint(l.position+way*std::max(0.25f*camera_.distance,0.2f),&end)) {
                const QLineF ray(at,end);
                for (const auto &pen:{QPen(QColor(0,0,0,150),4,l.enabled ? Qt::SolidLine : Qt::DashLine),QPen(shade,2,l.enabled ? Qt::SolidLine : Qt::DashLine)}) {
                    painter.setPen(pen);painter.drawLine(ray);
                    if (ray.length()>12) {
                        QLineF head(end,at);head.setLength(10);
                        QLineF left=head;left.setAngle(head.angle()+25);QLineF right=head;right.setAngle(head.angle()-25);
                        painter.drawLine(left);painter.drawLine(right);
                    }
                }
            }
            for (const auto &pen:{QPen(QColor(0,0,0,150),4),QPen(shade,2)}) {
                painter.setPen(pen);
                for (int k=0;k<8;++k) {
                    const double angle=k*M_PI/4;
                    painter.drawLine(QPointF(at.x()+10*std::cos(angle),at.y()+10*std::sin(angle)),QPointF(at.x()+14*std::cos(angle),at.y()+14*std::sin(angle)));
                }
            }
        } else {
            // Rays all around: a bulb.
            for (const auto &pen:{QPen(QColor(0,0,0,150),4),QPen(shade,2)}) {
                painter.setPen(pen);
                for (int k=0;k<4;++k) {
                    const double angle=M_PI/8+k*M_PI/2;
                    painter.drawLine(QPointF(at.x()+10*std::cos(angle),at.y()+10*std::sin(angle)),QPointF(at.x()+14*std::cos(angle),at.y()+14*std::sin(angle)));
                }
            }
        }
        painter.setPen(QPen(QColor(0,0,0,170),1.5));painter.setBrush(l.enabled ? QBrush(ink) : Qt::NoBrush);
        painter.drawEllipse(at,7,7);
        if (l.selected) {painter.setBrush(Qt::NoBrush);painter.setPen(QPen(QColor(255,255,255),2));painter.drawEllipse(at,18,18);painter.setPen(QPen(QColor(0,0,0,120),1));painter.drawEllipse(at,20,20);}
    }
    painter.setOpacity(1);painter.setBrush(Qt::NoBrush);
}
