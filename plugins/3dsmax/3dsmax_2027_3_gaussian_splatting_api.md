# Investigación técnica: Gaussian Splatting en 3ds Max 2027.3

**Fecha:** 27 de noviembre de 2026  
**Objetivo:** integrar un reproductor 3DGS/4DGS propio en C++, reutilizando la geometría, los modificadores y el renderizado nativo de 3ds Max, sin archivos PLY intermedios.

## 1. Resumen ejecutivo

Las pruebas realizadas en una instalación de 3ds Max han identificado dos interfaces Function Publishing que permiten acceder a los datos de puntos y gaussianos en memoria desde MAXScript: `PointObject` y `EditPoint`. Existen operaciones masivas para leer y escribir posiciones y atributos, crear puntos y canales y activar o desactivar puntos.

Se ha comprobado la lectura de la estructura de un Gaussian Splat real de **221.606 puntos**, incluidos 24 coeficientes SH adicionales, y la escritura masiva de sus posiciones mediante `EditPointMod`.

**Actualización 28-11-2026 (sección 8bis):** el SDK C++ instalado (2027.0) no contiene headers de Points ni de Gaussian Splat. La implementación está en un paquete aparte de Autodesk (`AdvancedModeling3dsMax2027\...\PointObject.dlm`), que exporta una API C++ completa (`MaxSDK::Points::PointObject`, `GWPointHolder`, `SimplePointObject`) y contiene `MaxSDK::GaussianSplat::GaussianSplatInterface`. Hay, por tanto, acceso C++ a buffers tipados, pero sin headers públicos. La invocación genérica mediante Function Publishing sigue siendo la única vía utilizable sin material adicional de Autodesk. Tampoco se ha demostrado aún la creación completa de gaussianos renderizables desde cero ni la reproducción en tiempo real.

## 2. Evolución del producto y documentación

Según las notas de versión consultadas durante la investigación:

- **2027.2:** introducción de Gaussian Splatting nativo, infraestructura Points, modificadores y compatibilidad con Arnold.
- **2027.3:** ampliación de herramientas de edición, visualización de splats en Nitrous, importación/exportación y soporte de secuencias PLY/SPZ.

La documentación del SDK C++ de 2027 no permitía determinar qué APIs se añadieron en las actualizaciones menores. La documentación de MAXScript sí refleja nuevas clases y funcionalidades de 2027.x. Las afirmaciones sobre funcionalidades de producto proceden de las notas consultadas, no de pruebas independientes de renderizado realizadas en esta investigación.

## 3. Clases e identificadores reales

Obtenidos mediante `showClass` en Max:

| Clase | Class_ID (hexadecimal) | Superclase |
|---|---|---|
| `GaussianSplat` | `0x6ba42878, 0x53a81685` | GeometryClass |
| `Editable_Point` | `0x446648d7, 0x53c70ee2` | GeometryClass |
| `EditPointMod` | `0x8267f2cc, 0x9cd3b561` | Modifier |
| `AffectChannelMod` | `0x569b7d21, 0x3adb3fbb` | Modifier |
| `GaussianSplatInfo` | `0x79ccbfde, 0x9022cde2` | UtilityPlugin |

### GaussianSplat

El objeto expone propiedades de importación, secuencias y visualización, entre ellas:

- `type`, `sequenceFile`, `sourceFile`, `startFrame`, `upAxis`, `units`, `preset`, `mergeOnLoad`.
- `viewportLimitEnabled`, `viewportLimitPercent`, `renderLimitEnabled`, `renderLimitPercent`.
- `displayPoints`, `displaySplatPercent`, `selectedSplatsOnly`, `splatDisplayType`, `pointSize`.
- `splatsAffectCamera`, `splatsAffectShadows`, `splatsAffectReflections`, `splatsAffectRefractions`, `splatsAffectMatteSurfaces`.
- `splatsColor`, `splatsIntensity`, `splatsRGBSpace`.

**Importante:** `selection[1].baseObject.PointObject` falla cuando el objeto base es `GaussianSplat`, con `Unknown property: "PointObject" in Gaussian Splat`. No debe confundirse con `Editable_Point`.

### Editable_Point

Expone la interfaz `PointObject`. Puede investigarse como objeto base para generar datos desde memoria, sin el coste potencial de un modificador de edición no destructivo.

### EditPointMod

Expone `EditPoint`. Permite acceder a los canales de un Gaussian Splat existente sin convertir su objeto base. Es la vía que ha funcionado en las pruebas de lectura y escritura.

### AffectChannelMod

Expone `affectChannelInterface`, con operaciones para crear, eliminar, ordenar y configurar operaciones sobre canales, así como presets. No es la vía preferente para transferir buffers completos.

### GaussianSplatInfo

Es un UtilityPlugin, no la interfaz de acceso a puntos. `showInterface GaussianSplatInfo` produjo un error.

## 4. API de puntos

Las firmas completas originales se adjuntan al final de este documento. Resumen de las operaciones relevantes:

| Función | Propósito |
|---|---|
| `GetPointCount` | Número de puntos |
| `AddPoints` / `DeletePoints` | Crear y eliminar puntos |
| `GetAllIds` / `GetActiveIds` | Enumerar identificadores |
| `GetPosition` / `SetPosition` | Acceso individual a posición |
| `GetPositions` / `SetPositions` | Acceso masivo a posiciones |
| `AddChannel` / `AddStandardChannel` | Crear canales personalizados o estándar |
| `GetChannelId` / `GetStandardChannelId` | Resolver identificadores de canales |
| `GetChannelProps` | Tipo y valor por defecto |
| `GetAllChannelNames` | Enumerar nombres |
| `GetChannelValue` / `SetChannelValue` | Acceso individual a atributos |
| `GetChannelValues` / `SetChannelValues` | Acceso masivo a atributos |
| `DeleteChannel` | Eliminar canal |
| `EnablePoints` / `DisablePoints` | Activación individual o masiva |
| `SetChannelAttribute` | Configurar `#TransformWithGeometry` |

`EditPoint` tiene firmas similares, pero requiere el nodo de escena `modNode` como argumento. Devuelve booleano en algunas operaciones que en `PointObject` devuelven void o directamente el valor.

### Tipos de canal admitidos

`#I8`, `#I16`, `#I32`, `#I64`, `#U8`, `#U16`, `#U32`, `#U64`, `#F32`, `#F64`, `#Point2`, `#Point3`, `#Point4`, `#Quat`, `#Matrix2`, `#Matrix3`, `#Color24`, `#Color48`, `#Color64`, `#BMMColor24`, `#BMMColor32`, `#BMMColor48`, `#BMMColor64`, `#BMMColorFloat`, `#IPoint3`.

### Canales estándar

`#Selection`, `#PointDisable`, `#Positions`, `#InstanceShape`, `#Color`, `#InstanceNormal`, `#Scale`, `#Rotation`, `#Transform`, `#PosOffset`, `#Velocity`, `#TimeScale`, `#TimeOffset`, `#PointTime`, `#CachingType`, `#SeedId`, `#GSScale`, `#GSOrient`, `#GSOpacity`, `#MaterialFlags`, `#MaterialColor`, `#MaterialOpacity`, `#MaterialLuminance`, `#MaterialRoughness`, `#MaterialShininess`.

## 5. Layout real de un Gaussian Splat importado

Número de puntos: **221.606**. Resultado obtenido mediante `EditPointMod.EditPoint`.

| ID observado | Nombre exacto | Tipo | Default |
|---:|---|---|---|
| 0 | `3dsMax Point Positions` | `#point3` | `[0,0,0]` |
| 1 | `Autodesk 3dsmax Selection` | `#F32` | `0.0` |
| 2 | `Autodesk 3dsmax Color` | `#BMMColorFloat` | `(color 102 102 102)` |
| 3 | `Autodesk 3dsmax GS-Scale` | `#point3` | `[1,1,1]` |
| 4 | `Autodesk 3dsmax GS-Orientation` | `#Quat` | `(quat 0 0 0 1)` |
| 5–7 | `Autodesk 3dsmax GS-nx`, `GS-ny`, `GS-nz` (mismo prefijo) | `#F32` | `0.0` |
| 8–31 | `Autodesk 3dsmax GS-f_rest_0` hasta `Autodesk 3dsmax GS-f_rest_23` | `#F32` | `0.0` |
| 32 | `Autodesk 3dsmax GS-Opacity` | `#F32` | `1.0` |

Los 24 coeficientes adicionales son compatibles con SH de grado 2 en el formato PLY convencional: 8 coeficientes no DC por cada componente RGB. No se debe asumir que todos los archivos tendrán el mismo grado.

Los IDs son los observados en esta instancia; resolverlos por nombre o enum y no codificarlos como constantes universales. Tampoco se ha confirmado si los nombres internos están garantizados entre versiones.

### Convenciones medidas (sonda del 28-11-2026)

Medidas con un PLY sintético de 10 puntos con valores conocidos, cargado con `GaussianSplat sourceFile:` en `3dsmaxbatch` (ajustes por defecto: `UpAxis 0`, `units 4`, `preSet 1`, unidad del sistema en pulgadas). Herramientas en `plugins/3dsmax/probe/` (sección 7bis). Todas las hipótesis aceptadas encajan en todos los puntos con error < 1e-7.

| Atributo PLY | Canal Max | Conversión observada |
|---|---|---|
| `x y z` | `3dsMax Point Positions` | `max = s · R · file`, con `s = 1/2.54` (el fichero se interpreta en cm; el sistema está en pulgadas) y `R = (x, z, −y)`: rotación de −90° en X. El +Y del fichero pasa a −Z en Max, es decir, se asume la convención de COLMAP/3DGS con −Y arriba. Sin traslación. |
| `scale_0..2` | `GS-Scale` (point3) | `s · exp(scale_i)`. **Lineal** y en unidades de Max, con los ejes locales en el mismo orden. |
| `opacity` | `GS-Opacity` (F32) | `sigmoid(opacity)`. **Lineal** en [0, 1]. |
| `rot_0..3` | `GS-Orientation` (Quat) | `rot_0` es `w`. Se normaliza y se aplica el cambio de marco: `q_max = q_R ⊗ q_file` (producto de Hamilton, con `q_R = (w 0.7071, x −0.7071, 0, 0)`). MAXScript la imprime como `(quat x y z w)`. Un cuaternión no unitario se guarda normalizado. |
| `f_dc_0..2` | `Color` (BMMColorFloat) | `clamp01(0.5 + C0 · f_dc)` con `C0 = 0.28209479`. Va en lineal, sin conversión sRGB. **Los valores fuera de [0, 1] se recortan** (leídos por MAXScript, ×255 en `Color`): el DC por encima de 1 se pierde. |
| `f_rest_k` | `GS-f_rest_k` (F32, un canal por coeficiente) | Se copian **en crudo** con el mismo índice, en el orden planar de INRIA. **No se rotan** con el cambio de marco. |
| `nx ny nz` | `GS-nx/ny/nz` (F32) | En crudo: ni se rotan ni se normalizan. |

Los IDs de canal cambian entre objetos: en esta carga `GS-Opacity` era el 3 y `Color` el 4, mientras que en el splat de 221.606 puntos eran el 32 y el 2. Hay que resolverlos siempre por nombre.

### Convenciones aún pendientes

- Si Nitrous y Arnold evalúan los SH y en qué marco. Como `f_rest` no se rota mientras posiciones y orientaciones sí, el renderer tiene que llevar la dirección de vista al marco del fichero para que el color dependiente de la vista sea correcto. Hay que comprobarlo visualmente.
- Si el recorte del color a [0, 1] ocurre al importar o solo al convertir a `Color` de MAXScript. Para comprobarlo, escribir un valor > 1 con `SetChannelValues` y releerlo.
- El significado de los enums `UpAxis` y `units`, y cómo cambia la conversión con otros valores. Basta con repetir la sonda variando esos parámetros.
- Si crear los canales con estos nombres en un `Editable_Point` vacío basta para obtener un objeto renderizable como splats.

## 6. Benchmark realizado

Sobre `GaussianSplat` con `EditPointMod`, en MAXScript:

| Operación | Tiempo | Resultado |
|---|---:|---|
| `GetAllIds` | 28 ms | 221.606 IDs esperados |
| `GetPositions` | 51 ms | true; 221.606 posiciones |
| `SetPositions` | 26 ms | true |
| `redrawViews()` | 69 ms | completado |
| Total secuencial medido | 174 ms | lectura, escritura y redraw |
| Escritura + redraw | 95 ms | equivalente aritmético a 10,5 FPS |

La escritura de posiciones equivale aproximadamente a 8,52 millones de posiciones/s. Para 30 FPS el presupuesto total es 33,33 ms/frame; la escritura medida ya ocupa el 78% de dicho presupuesto.

### Limitaciones de esta medición

- Una sola medición, sin calentamiento ni percentiles.
- Se escribieron las mismas posiciones, no una secuencia cambiante.
- No se midieron escalas, orientación, color, opacidad ni SH.
- `redrawViews()` no mide necesariamente el tiempo de GPU completo ni representa FPS sostenidos.
- No se ha aislado el coste de MAXScript, Function Publishing, modificador, notificaciones, evaluación de escena y GPU.
- Hardware, resolución de viewport y configuración de visualización de esta prueba no registrados.

Por tanto, 10,5 FPS es una estimación aritmética para estas dos operaciones, no un benchmark de reproducción 4DGS.

## 6bis. Benchmark de un frame completo (28-11-2026)

Un frame sintético de **288.000 splats con SH de grado 3** (53 canales: posición, escala, orientación, color, opacidad, nx/ny/nz y 45 `f_rest`), en `3dsmaxbatch` y sin viewport. Herramientas: `probe/make_bench_ply.py` + `probe/bench_fp.ms`.

| Operación | Tiempo | Memoria |
|---|---:|---|
| Cargar el PLY (`GaussianSplat.sourceFile`) | 255 ms | — |
| Leer los 53 canales (`EditPoint.GetChannelValues`) | 6,8 s | +1,1 GB (arrays MAXScript) |
| Construir un array MAXScript de 288k float / point3 / quat | 177 / 101 / 96 ms | — |
| **Escribir el frame vía `EditPointMod`**, 3 vueltas | **11,8 s → 14,5 s → 19,5 s** | +190 MB por vuelta |
| Evaluar la pila tras escribir (`EditPointMod`) | 186 → 262 → 387 ms | — |
| **Escribir el frame vía `Editable_Point.PointObject`**, 2 vueltas | **1,51 s / 1,55 s** | estable |
| `SetPositions` tipado (`EditPointMod` / `Editable_Point`) | 44 / 28 ms | — |

Un canal F32 de 288k valores cuesta unos 200 ms vía `EditPointMod` y unos 29 ms vía `Editable_Point`.

Conclusiones:

- `EditPointMod` registra cada escritura como una operación de edición (clases `EditPointSetChannelDataOp`, etc.). Cada vuelta es más lenta y ocupa más memoria, así que no sirve para escribir por frame.
- `Editable_Point` permite unos **0,6 fps con SH 3**. Sin SH (posición, escala, orientación, color y opacidad) serían unos 150–200 ms por frame, unos 5 fps, sin contar la reconstrucción de buffers de Nitrous, que en batch no se mide.
- ~~Hacer la misma llamada desde C++ no cambia mucho.~~ **Corregido el 28-11-2026 al implementar el plugin:** el `value array` de `SetChannelValues` no es de valores MAXScript (`Value*`), sino de `FPValue*` (`TYPE_FPVALUE_TAB`), y desde C++ se rellenan tipados sin crear objetos MAXScript. Con unos 200k splats, un frame nativo tarda **unos 50 ms sin SH y 235 ms con SH de grado 2** (24 canales), frente a 1,5 s desde MAXScript.
- Son datos aleatorios en modo batch. Sirven como orden de magnitud, no como medida del viewport.

## 9bis. Viabilidad de un reproductor VGS (28-11-2026)

**Veredicto:** reproducir VGS en tiempo real a través de las Points nativas no es viable con la API pública (ver 6bis). Sí es viable con un objeto propio que tenga dos caminos.

### Camino 1: viewport en tiempo real con renderer propio (SDK público)

- El SDK 2027.0 incluye `MaxSDK::Graphics::ICustomRenderItem` (`Realize`/`Display`/`HitTest`), buffers de vértices, efectos HLSL y acceso a D3D11 mediante `ID3D11GraphicsWindow::GetDevice()` (`include/id3d11graphicswindow.h`). El ejemplo `howto/Graphics/GPUParticle` dibuja partículas con un render item propio y stream-out.
- Los datos vienen de `vgsbridge`, igual que en Blender, Houdini y Unreal: `vgsb_open`/`vgsb_schedule`/`vgsb_acquire`, o la vía empaquetada con evaluación en GPU que en Unreal da 60–80 fps con 16 capturas de 288k.
- La ordenación y el dibujo de splats se portan a HLSL de D3D11 a partir de los shaders existentes.
- Que el número de splats cambie entre frames no da problemas.
- No depende de 2027.3 ni del paquete Advanced Modeling.
- Riesgos: el estado de D3D11 compartido con Nitrous (guardar y restaurar), el orden de la transparencia respecto a otros objetos y la selección en el viewport.

### Camino 2: render final y modificadores con Points nativas (solo 2027.3)

- En una evaluación para render, `Eval(t)` devuelve un `Editable_Point` creado por Class_ID (`0x446648d7, 0x53c70ee2`) y rellenado por Function Publishing (`PointObject`), con las convenciones de la sección 5. Cuesta unos 1,5–2 s por frame con SH 3, asumible en render offline.
- Arnold y los modificadores nativos verían un objeto de Max normal sin necesidad de los headers privados.
- Pendiente de comprobar:
  - Que MAXtoA renderiza un `Editable_Point` con canales GS creado desde cero. `ArnoldGaussianSplatsObject.dlo` solo lee un PLY, así que no lo demuestra.
  - En qué marco evalúa el renderer los SH.
  - Si el recorte del color a [0, 1] es del canal o del importador.
- Con headers oficiales de `GW::PointCloud`, el relleno bajaría a milisegundos y quizá se podría usar el renderer nativo también en el viewport.

V-Ray tiene su propia geometría gaussiana; queda fuera de este estudio.

### Orden de trabajo propuesto

1. Prueba en batch de Arnold con un `Editable_Point` con canales GS creado desde cero. Decide el camino 2.
2. Prototipo del camino 1: un objeto que dibuje un frame estático con `ICustomRenderItem`. Es el riesgo técnico principal.
3. Plugin completo siguiendo el patrón del de Houdini: tiempo, densidad, SH, UI, seguimiento del `.vgs` en el gestor de assets para render en red, y cambio de camino según se evalúe para viewport o para render.

## 7. Scripts de diagnóstico

### Identificación de clases e interfaces

```maxscript
showClass "GaussianSplat*"
showClass "Editable_Point*"
showClass "EditPointMod*"
showClass "AffectChannelMod*"

(
    objs = #(Editable_Point(), EditPointMod(), AffectChannelMod())
    for obj in objs do
    (
        format "\n===== % =====\n" (classOf obj)
        showProperties obj
        showInterfaces obj
        format "Interfaces: %\n" (getInterfaces obj)
    )
)
```

### Inspección de canales (vía probada)

Seleccionar un Gaussian Splat importado. Añade un modificador a la escena; usar una copia si se desea conservar el original.

```maxscript
(
    obj = selection[1]
    m = EditPointMod()
    addModifier obj m
    api = m.EditPoint
    count = 0
    names = #()
    api.GetPointCount obj &count
    api.GetAllChannelNames obj &names
    format "Point count: %\n" count
    for name in names do
    (
        cid = 0
        dtype = #F32
        defval = undefined
        if api.GetChannelId name obj &cid do
        (
            api.GetChannelProps cid obj &dtype &defval
            format "% | ID: % | Type: % | Default: %\n" name cid dtype defval
        )
    )
)
```

### Benchmark de posiciones (ejecutado)

```maxscript
(
    obj = selection[1]
    m = undefined
    for mod in obj.modifiers do
        if classOf mod == EditPointMod do m = mod
    api = m.EditPoint
    ids = #()
    positions = #()
    t = timestamp()
    api.GetAllIds obj &ids
    format "GetAllIds: % ms\n" (timestamp() - t)
    t = timestamp()
    ok = api.GetPositions ids obj &positions
    format "GetPositions: % ms | OK: %\n" (timestamp() - t) ok
    format "Number of positions: %\n" positions.count
    if ok do
    (
        t = timestamp()
        ok = api.SetPositions ids positions obj
        format "SetPositions: % ms | OK: %\n" (timestamp() - t) ok
        t = timestamp()
        redrawViews()
        format "Redraw: % ms\n" (timestamp() - t)
    )
)
```

### Benchmark de canales (propuesto; pendiente de ejecución)

```maxscript
(
    obj = selection[1]
    m = undefined
    for mod in obj.modifiers do
        if classOf mod == EditPointMod do m = mod
    api = m.EditPoint
    ids = #()
    api.GetAllIds obj &ids
    channels = #(
        "3dsMax Point Positions",
        "Autodesk 3dsmax GS-Scale",
        "Autodesk 3dsmax GS-Orientation",
        "Autodesk 3dsmax GS-Opacity",
        "Autodesk 3dsmax Color",
        "Autodesk 3dsmax GS-f_rest_0"
    )
    totalRead = 0
    totalWrite = 0
    with redraw off
    (
        for name in channels do
        (
            cid = 0
            values = #()
            if api.GetChannelId name obj &cid do
            (
                t = timestamp()
                ok = api.GetChannelValues cid ids obj &values
                readMs = timestamp() - t
                if ok do
                (
                    t = timestamp()
                    ok = api.SetChannelValues cid ids values obj
                    writeMs = timestamp() - t
                    if ok do
                    (
                        totalRead += readMs
                        totalWrite += writeMs
                    )
                    format "% | Read: % ms | Write: % ms | OK: %\n" name readMs writeMs ok
                )
            )
        )
    )
    format "\nTotal read: % ms\n" totalRead
    format "Total write: % ms\n" totalWrite
)
```

Este benchmark incluye solo un canal SH representativo. No es una medición de todos los SH ni de la actualización completa de un frame. Ejecutar sobre una copia.

## 7bis. Sonda de convenciones (`plugins/3dsmax/probe/`)

- `make_probe_ply.py [out.ply] [--sh-degree N]` genera un PLY 3DGS binario de 10 puntos, cada uno dedicado a una convención (escala isótropa y anisótropa, opacidades 0.5/0.25/0.9, cuaternión unitario y no unitario, DC dentro y fuera de rango, rampa de SH, escala 1). También escribe `*.expected.json` con los valores crudos. Las normales llevan una etiqueta de identidad (`nx = 1000 + i`) para emparejar los puntos aunque Max los reordene.
- `probe_dump.ms` carga el PLY con `GaussianSplat()` + `.sourceFile` (o usa el objeto seleccionado) y vuelca a JSON todas las propiedades, posiciones y canales mediante un `EditPointMod` aplicado a una copia.
- `analyze_probe.py` ajusta la transformación de posiciones y contrasta cada hipótesis (log/lineal, logit/sigmoid, orden y marco del cuaternión, fórmula del color, SH, normales).

```powershell
python make_probe_ply.py
& 'C:\Program Files\Autodesk\3ds Max 2027\3dsmaxbatch.exe' probe_dump.ms -mxsString "ply:$PWD\vgs_probe.ply" -mxsString "out:$PWD\vgs_probe.max.json"
python analyze_probe.py
```

En modo batch, `EditPoint` necesita que la pila esté evaluada. Sin `classOf node` después de `addModifier`, `GetPointCount` devuelve `false` y deja el valor de salida sin inicializar. Una ejecución completa en batch tarda unos 30 s.

## 8. Acceso desde C++

### Instanciación mediante SDK genérico

Ejemplo conceptual, no compilado contra el SDK 2027:

```cpp
#include <max.h>

const Class_ID editablePointId(0x446648d7, 0x53c70ee2);
const Class_ID gaussianSplatId(0x6ba42878, 0x53a81685);

auto* obj = static_cast<Object*>(
    GetCOREInterface()->CreateInstance(GEOMOBJECT_CLASS_ID, editablePointId));
// Comprobar obj != nullptr; gestionar propiedad y ciclo de vida según SDK.
```

Los Class_ID son reales; la creación mediante este código y la gestión de la instancia aún no se han probado.

### Function Publishing

Investigar `FPInterface`, `GetDesc()`, `FindFn()` e `Invoke()` para resolver las funciones publicadas por nombre y sus tipos reales. También las interfaces enumerables del objeto (`NumInterfaces`, `GetInterfaceAt` donde estén disponibles) y `GetInterface` con un Interface_ID válido.

Los arrays tipados de Function Publishing, como `TYPE_POINT3_TAB`, `TYPE_INT_TAB` y `TYPE_FLOAT_TAB`, podrían evitar parte del overhead del intérprete, pero `SetChannelValues` publica un array genérico de valores, lo que puede exigir boxing, conversión y copias adicionales. Inspeccionar los descriptores reales antes de implementar. No confundir los Class_ID anteriores con Interface_ID, todavía desconocidos.

Una interfaz publicada en MAXScript no implica por sí sola un contrato C++ público y soportado ni acceso a punteros crudos.

### Localización de headers

Desde PowerShell, en la raíz del SDK:

```powershell
Get-ChildItem -Recurse -Include *.h,*.hpp,*.cpp |
    Select-String -Pattern 'Gaussian|Splat|PointObject|PointChannel|PointCloud|EditPoint|GSOpacity|GSOrient|GSScale|6ba42878|446648d7'
```

Pendiente: comprobar la versión exacta de los headers y librerías descargables, los Interface_ID y la documentación de ABI/compatibilidad.

## 8bis. Hallazgos en el SDK instalado y en los binarios (28-11-2026)

### SDK

- `C:\Program Files\Autodesk\3ds Max 2027 SDK` corresponde a **2027.0** (`core.lib` de febrero de 2026). 3ds Max instalado: **29.3.0.31295 (2027.3)**.
- La búsqueda en `maxsdk\include` de `Gaussian|Splat|PointObject|EditPoint|GSOpacity|GSOrient|GSScale` y de los Class_ID solo devuelve falsos positivos (filtros `Gaussian_3x3` en `GraphicsEnums.h`, `kFilterTypeGaussian` en `MaxOpenVDBInterface.h`, el mapa procedural Splat y Particle Flow).
- `include\PointCloud\IPointCloud.h` es la API de nubes de puntos ReCap, no el sistema Points de 2027.x.
- `core.dll`, `Geom.dll`, `DataBridge.dll` y `MaxRestrictedSdk.dll` no exportan símbolos de splats ni de `PointCloud`.

### Dónde vive la implementación

Points y Gaussian Splat no forman parte del núcleo, sino del paquete **Advanced Modeling Tools for 3ds Max 2027** (versión 1.16.0.9, `SeriesMin="2027.3"`):

```text
C:\ProgramData\Autodesk\ApplicationPlugins\AdvancedModeling3dsMax2027\
  PackageContents.xml
  Contents\bin\PointObject.dlm      (24 MB: Points, GaussianSplat, EditPointMod, AffectChannelMod...)
  Contents\bin\MN2.dll              (GW::PointCloud, almacenamiento real de canales)
  Contents\bin\MN2Convert.dll, MN2Operations.dll
  Contents\macroscripts\PointObject.mcr
  Contents\Presets\AffectChannelPresets\Add_GaussianSplat_Channels.affectChannelPreset
```

`PointObject.dlm` importa, entre otros, `core.dll`, `GraphicsDriver.dll`, `MaxRestrictedSdk.dll`, `MN2.dll`, `Geom.dll` y `tbb12.dll`. El preset `Add_GaussianSplat_Channels` debería mostrar cómo se crean los canales GS sobre un objeto Points; pendiente de leer.

### API C++ exportada por `PointObject.dlm`

312 exportaciones (obtenidas con `dumpbin /exports` + `undname`). Las relevantes:

- **`MaxSDK::Points::PointObject`** (`Object` completo): `Eval`, `UpdatePointCloud(TimeValue)`, `GetGWPointHolder()`, `GetConstGWPointHolder()`, `SetPoint(GW::PointCloud const&)`, `HasGaussianSplatData(int&)`, `GetChannelNames`, `GetChannelIndex`, `GetChannelNameMap`, `PointChanged(bool)`, `PointsWereChanged`, `IsSequenceMode`, `LoadSourceFile`, `ConvertToType`, `PrepareDisplay`, `UpdatePerNodeItems`, `GetInterface(Interface_ID)`.
- **`MaxSDK::Points::GWPointHolder`** (contenedor de canales sobre `GW::PointCloud`): `GetPoint()` → `GW::PointCloud&`, `SetPoint`, `GetChannelIdByName`, `GetChannelIdByIndex`, `EstablishStandardChannel(WStr, bool, GenericChannelId&)`, `GetChannelDataType`, `GetChannelType`, `AddPoint`, `MovePoints`, `DeletePointIds`, `SetPointsActive`, `GetActivePointIds`, `GetEnabledPointCount`, `CompressToActivePoints`, `PointChanged`, `PointChannelsChanged`, `InvalidateGeomCache`, `BuildBoundingBox`.
- **`SimplePointObject`**: clase base para objetos Points procedurales, análoga a `SimpleObject`, con `virtual UpdatePointCloud(TimeValue)`, `GetValidity`, `SetValidity`, `PointInvalid`, `Eval`. Es el punto de extensión natural para un reproductor 4DGS que genere el frame en función del tiempo.
- **`CreateNewPointObject()`**, `CreatePointObjectForCell(...)`.
- Convertidores: `PointToGaussianSplatConverter`, `GaussianSplatInterfaceToPointConverter`, `GaussianSplatInterfaceToDeformableConverter`, `MeshToPointConverter`, `PointToMeshConverter`, `PointToPolyConverter`, `PolyToPointConverter`.

`MN2.dll` exporta `GW::PointCloud` (constructores con `AbiVersion`, `p()` → `GW::Point_Component`, `Point_Component::GetChanId_Positions`, `Delete`). Los identificadores de punto y canal son `GW::detail::GenericDataId<GW::PointCloudComponentType,0>` y `GW::detail::GenericChannelId<GW::PointCloudComponentType>`.

### Clases internas visibles por RTTI (no exportadas)

`MaxSDK::GaussianSplat::GaussianSplatInterface` (`BaseInterface`), `GaussianSplatObject`, `GaussianSplatRenderer` / `GaussianSplatRendererInstance` (render items de Nitrous), `GaussianConversionInterface`, `GaussianSplatInfo`, `PointObjectScriptInterface`, `EditPointScriptInterface`, `EditPointMod`, `PointContainerObject`, `PLYExportParamStaticInterface`, además de `RenderTimeInstancingInterface`/`RenderTimeInstancingInterface2`.

`GaussianSplatInterface` es probablemente el contrato que consultan los renderers (se obtiene mediante `GetInterface(Interface_ID)`). Su Interface_ID y su vtable no son conocidos.

### Otros consumidores

- `MAXtoA_2027\bin\ArnoldGaussianSplatsObject.dlo` es un objeto Arnold propio que carga un PLY (`SplatsFile`), no un lector de los splats de Max; solo importa `core`, `Geom`, `maxutil`, `ParamBlk2`, `bmm` y `ArnoldProceduralBase`. `MAXtoA.dlr` contiene la cadena "Gaussian Splat".
- V-Ray (`vrender2025.dlr`, `vraygaussiansgeom*.dlo`) tiene su propia geometría gaussiana.

### Consecuencias

- **Existe** acceso C++ a canales tipados sin `FPValue` y una base procedural (`SimplePointObject`) para generar puntos por tiempo.
- **No es utilizable sin headers**: los símbolos desmanglados dan firmas, pero no el layout de las clases, las vtables, los enums (`PointChannelType`, `SpecialAttribute`) ni los Interface_ID. Heredar de `SimplePointObject` o manipular `GW::PointCloud` con headers reconstruidos sería frágil y no distribuible.
- El plugin dependería además de `PointObject.dlm` y `MN2.dll` del paquete Advanced Modeling, que tiene su propio versionado (1.16.0.9) independiente del de Max.
- Hasta obtener headers oficiales, la vía viable sigue siendo Function Publishing (`EditPoint`/`PointObject`) desde C++.

## 9. Arquitectura propuesta para un reproductor 4DGS

```mermaid
flowchart TD
    A[Formato 4DGS propietario] --> B[Decodificador C++ / caché temporal]
    B --> C[Buffers de posición, escala, orientación, color, opacidad y SH]
    C --> D[API Points de Autodesk]
    D --> E[Objeto de geometría nativo]
    E --> F[Nitrous]
    E --> G[Arnold / motores compatibles]
```

Objetivo: evitar PLY temporales, reutilizar la integración nativa con Max y minimizar copias CPU/GPU. Es una arquitectura propuesta; las conexiones de bajo nivel todavía no están demostradas.

Para un reproductor, cachear IDs cuando su estabilidad esté garantizada y evitar releer atributos ya conocidos. Evaluar un pool de puntos preasignado y `EnablePoints`/`DisablePoints` cuando cambia el número de gaussianos, verificando antes el impacto real sobre evaluación y renderizado.

Preferir un objeto procedural compatible con el sistema Points frente a modificar arbitrariamente la escena en callbacks de tiempo, si el SDK lo permite. Verificar evaluación por tiempo, caché, render offline, undo, serialización, notificaciones y seguridad de hilos.

## 10. Plan de validación técnica

1. Repetir el benchmark sobre `Editable_Point` sin `EditPointMod`; la conversión mediante `canConvertTo`/`convertTo` es una opción a comprobar, y altera el objeto.
2. Medir canales individuales y todos los atributos dinámicos, con y sin redraw, durante múltiples frames con valores realmente distintos.
3. Crear un único gaussiano desde cero con `AddPoints` y `AddStandardChannel`; verificar viewport y Arnold. Comparar con un PLY sintético de referencia para validar escalas, rotaciones, color y opacidad.
4. Inspeccionar cómo se crean los canales SH y verificar visualmente su respuesta al cambiar la cámara.
5. Implementar un prototipo C++ mediante Function Publishing, comparar con MAXScript y localizar una API tipada directa si existe.
6. Medir 221.606, 350.000 y 500.000 puntos; registrar hardware, escena, ajustes, mediana, p95, uso de RAM/VRAM, coste de decodificación y tiempo de GPU.
7. Verificar cambios en el número de puntos, invalidación parcial, evaluación temporal y render offline.
8. Confirmar con Autodesk el soporte contractual de las APIs antes de distribuir un plugin comercial.

## 11. Preguntas concretas para Autodesk

- ¿Están disponibles los headers C++ de `PointObject` y `EditPoint` para 2027.3? ¿Cuál es la descarga y versión correctas? El SDK 2027.0 no los incluye.
- ¿Se publicarán los headers de `MaxSDK::Points` (`PointObject`, `GWPointHolder`, `SimplePointObject`), `GW::PointCloud` (MN2) y `MaxSDK::GaussianSplat::GaussianSplatInterface`, que `PointObject.dlm` y `MN2.dll` ya exportan o implementan?
- ¿Cuál es el contrato de compatibilidad del paquete Advanced Modeling (1.16.0.9) frente a las versiones de Max? ¿Puede un plugin de terceros enlazar contra `PointObject.dlm`?
- ¿Cuáles son sus Interface_ID y las clases base del sistema Points?
- ¿Existe una API pública de acceso directo a los canales tipados, sin `FPValue` ni boxing?
- ¿Se puede implementar un objeto procedural Points que produzca gaussianos en `Eval(TimeValue)`?
- ¿Cómo se notifican cambios de atributos y se invalidan parcialmente los buffers de Nitrous?
- ¿Hay soporte de actualización masiva sin reevaluación por canal?
- ¿Se pueden proporcionar buffers GPU o interoperar con CUDA/D3D sin readback a CPU?
- ¿Qué grado de SH soporta el viewport y cuál el render? ¿En qué marco se evalúan los `f_rest`, que el importador no rota? ¿Por qué se recorta el color DC a [0, 1]? (Las convenciones de importación ya están medidas; ver sección 5.)
- ¿Está soportada la invocación de estas interfaces mediante Function Publishing desde plugins comerciales C++?

## 12. Estado de las conclusiones

| Capacidad | Estado |
|---|---|
| Existencia de PointObject / EditPoint | Confirmada por introspección |
| Enumeración y lectura de metadatos de canales reales | Probada |
| Lectura y escritura masiva de posiciones | Probada |
| Lectura/escritura masiva de otros atributos | Firmas confirmadas; ejecución pendiente |
| Creación/eliminación de puntos y canales | Firmas confirmadas; ejecución pendiente |
| Presencia de coeficientes SH en el objeto importado | Probada |
| Convenciones PLY → canales (unidades, marco, escala, opacidad, cuaternión, color, SH) | Medidas con la sonda (sección 5) |
| Creación programática de `GaussianSplat` desde un PLY (`sourceFile`) y lectura en `3dsmaxbatch` | Probada |
| Visualización SH completa en Nitrous | Pendiente |
| Generación de gaussianos renderizables desde cero | Pendiente |
| Invocación C++ Function Publishing | Propuesta, sin compilar |
| Headers C++ específicos en el SDK 2027.0 instalado | No existen |
| API C++ de bajo nivel (`PointObject`, `GWPointHolder`, `SimplePointObject`, `GW::PointCloud`) | Exportada por `PointObject.dlm`/`MN2.dll`; sin headers |
| `GaussianSplatInterface` | Existe (RTTI); Interface_ID y vtable desconocidos |
| Acceso directo CPU/GPU | No confirmado |
| Reproducción 4DGS a 30 FPS | No viable vía Points nativas (0,6 fps con SH 3 en `Editable_Point`, sección 6bis); prevista con renderer propio (9bis) |
| Escritura por frame vía `EditPointMod` | Descartada: acumula operaciones, cada vez más lenta |
| Arnold renderiza un `Editable_Point` con canales GS creado desde cero | Probado (batch, también desde el plugin) |
| Relleno de `Editable_Point` desde C++ con `FPValue` tipados | Probado: unos 50 ms sin SH y 235 ms con SH 2, para unos 200k splats |
| Plugin `VGS Capture` (viewport propio + splats nativos al renderizar) | Implementado (sección 12bis) |

**Conclusión:** existe una base funcional para investigar una integración nativa. El principal riesgo no es la ausencia de representación de datos, sino la disponibilidad de una API C++ soportada, el coste de transferencia y la evaluación/renderización por frame.

## 12bis. Implementación (28-11-2026)

El plugin está en `plugins/3dsmax/` y sus notas de trabajo, en inglés, en `plugins/3dsmax/README.md`. Sigue la arquitectura de 9bis:

- **Viewport:** un render item propio de Nitrous (`ICustomRenderItem`) con un efecto HLSL. Proyecta cada gaussiana a una elipse en pantalla (EWA), ordena de atrás adelante en CPU con radix sort, evalúa los SH por vista y hace una segunda pasada que escribe la profundidad de los núcleos opacos. Con unos 200k splats recorre 61 frames, decodificando cada uno exacto, en 2,0 s (unos 30 fps).
- **Render:** entre `NOTIFY_PRE_RENDER` y `NOTIFY_POST_RENDER`, `Eval` devuelve un `Editable_Point` propio y bloqueado (`LockObject`, el patrón de `morphcnt.cpp`), rellenado por Function Publishing. MAXtoA no llama a `RenderBegin` en los objetos, y por eso hacen falta las notificaciones. Arnold lo renderiza correctamente.
- Detalles de Function Publishing desde C++ que costó averiguar:
  - Los parámetros por referencia (`&`) se pasan con memoria propia que se desengancha del `FPValue` antes de destruirlo.
  - `AddChannel` recibe el nombre según el tipo que declare.
  - Los valores de canal son `FPValue` tipados (`TYPE_POINT3_BV`, `TYPE_QUAT_BV`, `TYPE_FLOAT`, `TYPE_FRGBA_BV`).
- En un `PackageContents.xml`, Max solo carga los módulos de `Components Description="plugins parts"`.
- Pendiente: pruebas interactivas (rollouts, importación, reproducción en tiempo real con la barra de tiempo), la ruta empaquetada en GPU y comprobar el marco de los SH en Arnold.

## 13. Referencias de documentación consultadas durante la conversación

- [Novedades 3ds Max 2027.2](https://help.autodesk.com/cloudhelp/2027/ENU/3dsMax-WhatsNew/files/GUID-D11D1F34-C9FF-4981-AAE3-5A969986FCF4.html)
- [Novedades 3ds Max 2027.3](https://help.autodesk.com/cloudhelp/2027/ENU/3dsMax-WhatsNew/files/GUID-A75DA95B-3ED4-4650-ACA0-16B9F5551D55.html)
- [Novedades MAXScript 2027](https://help.autodesk.com/cloudhelp/2027/ENU/MAXScript-Help/files/What-is-New-in-MAXScript/What-s-New-in-MAXScript-in-3ds.html)
- [Novedades SDK C++ 2027](https://help.autodesk.com/cloudhelp/2027/ENU/MAXDEV-Developer/files/what_s_new/whats_new_3dsmax_2027_sdk.html)
- [3ds Max API y descarga SDK](https://aps.autodesk.com/developer/overview/3ds-max-api)

Enlaces recuperados de la investigación previa, no revalidados para la elaboración de este documento. La fuente primaria de las firmas, canales y tiempos es la salida de MAXScript proporcionada por el usuario.

## Apéndice A. Volcado original de interfaces y propiedades

Salida de MAXScript aportada durante la investigación, conservada para facilitar una implementación posterior.

```text

===== Editable_Point =====
  .useSoftSelection : boolean
  .softSelectionDistance : worldUnits
  .softSelectionFalloffType : integer
  .displayPoints : boolean
  .instanceDisplay : boolean
  .instanceDisplayType : integer
  .displayLimit : integer
  .viewportLimitEnabled : boolean
  .viewportLimitPercent : float
  .renderLimitEnabled : boolean
  .renderLimitPercent : float
  .displayIcon : boolean
  .iconSize : worldUnits
  .displaySplatPercent : float
  .selectedSplatsOnly : boolean
  .splatsAffectCamera : boolean
  .splatsAffectShadows : boolean
  .splatsAffectReflections : boolean
  .splatsAffectRefractions : boolean
  .splatsAffectMatteSurfaces : boolean
  .splatsColor : color
  .splatsIntensity : float
  .splatsRGBSpace : integer
  .pointSize : float
  .splatDisplayType : integer
  .selectSimilarTo : integer
  .selectSimilarToChannelName : string
  .selectSimilarToNamedSelectionName : string
  .instanceNodes : node array
  .instanceTypes : integer array
  .sourceFile : filename
  .upAxis : integer
  .units : integer
  .preset : integer
  .mergeOnLoad : boolean
  .type : integer
  .startFrame : integer
  .doBuildInstanceDisplayChannel : boolean
  Interface: PointObject
   Properties:
   Methods:
    <integer>GetPointCount()
    <boolean>AddChannel <string>channelName <enum>dataType <value>defaultValue <&integer>channelIdOut
       dataType enums: {#I8|#I16|#I32|#I64|#U8|#U16|#U32|#U64|#F32|#F64|#Point2|#Point3|#Point4|#Quat|#Matrix2|#Matrix3|#Color24|#Color48|#Color64|#BMMColor24|#BMMColor32|#BMMColor48|#BMMColor64|#BMMColorFloat|#IPoint3}
       channelIdOut is Out parameter
    <boolean>AddStandardChannel <enum>channelName <&integer>channelIdOut
       channelName enums: {#Selection|#PointDisable|#Positions|#InstanceShape|#Color|#InstanceNormal|#Scale|#Rotation|#Transform|#PosOffset|#Velocity|#TimeScale|#TimeOffset|#PointTime|#CachingType|#SeedId|#GSScale|#GSOrient|#GSOpacity|#MaterialFlags|#MaterialColor|#MaterialOpacity|#MaterialLuminance|#MaterialRoughness|#MaterialShininess}
       channelIdOut is Out parameter
    <boolean>GetChannelId <string>channelName <&integer>channelIdOut
       channelIdOut is Out parameter
    <boolean>GetStandardChannelId <enum>channelName <&integer>channelIdOut
       channelName enums: {#Selection|#PointDisable|#Positions|#InstanceShape|#Color|#InstanceNormal|#Scale|#Rotation|#Transform|#PosOffset|#Velocity|#TimeScale|#TimeOffset|#PointTime|#CachingType|#SeedId|#GSScale|#GSOrient|#GSOpacity|#MaterialFlags|#MaterialColor|#MaterialOpacity|#MaterialLuminance|#MaterialRoughness|#MaterialShininess}
       channelIdOut is Out parameter
    <boolean>GetChannelProps <integer>channelId <&enum>dataTypeOut <&value>defaultValueOut
       dataTypeOut enums: {#I8|#I16|#I32|#I64|#U8|#U16|#U32|#U64|#F32|#F64|#Point2|#Point3|#Point4|#Quat|#Matrix2|#Matrix3|#Color24|#Color48|#Color64|#BMMColor24|#BMMColor32|#BMMColor48|#BMMColor64|#BMMColorFloat|#IPoint3}
       dataTypeOut is Out parameter
       defaultValueOut is In and Out parameter
    <boolean>DeleteChannel <integer>channelId
    <void>AddPoints <point3 array>positions <&integer array>idsOut
       idsOut is In and Out parameter
    <boolean>GetPosition <integer>pointId <&point3>positionOut
       positionOut is Out parameter
    <boolean>GetPositions <integer array>pointIds <&point3 array>positionsOut
       positionsOut is In and Out parameter
    <boolean>SetPosition <integer>pointId <point3>position
    <boolean>SetPositions <integer array>pointIds <point3 array>positions
    <boolean>GetChannelValue <integer>channelId <integer>pointId <&value>valueOut
       valueOut is In and Out parameter
    <boolean>GetChannelValues <integer>channelId <integer array>pointIds <&value array>valuesOut
       valuesOut is In and Out parameter
    <boolean>SetChannelValue <integer>channelId <integer>pointId <value>value
    <boolean>SetChannelValues <integer>channelId <integer array>pointIds <value array>values
    <void>GetSelectedIds <&integer array>pointIds
       pointIds is In and Out parameter
    <boolean>SelectIds <integer array>pointIds <boolean>select
    <boolean>InvertSelection()
    <boolean>DeletePoints <integer array>pointIds
    <boolean>DisablePoints <integer array>pointIds
    <boolean>EnablePoints <integer array>pointIds
    <void>GetAllIds <&integer array>pointIdsOut
       pointIdsOut is Out parameter
    <void>GetActiveIds <&integer array>pointIds
       pointIds is In and Out parameter
    <void>SelectAllPoints()
    <void>DeselectAllPoints()
    <boolean>AddInstanceNode <node>node <&integer>indexOut
       indexOut is Out parameter
    <void>GetStandardChannelEnums <&enum array>enumsOut
       enumsOut enums: {#Selection|#PointDisable|#Positions|#InstanceShape|#Color|#InstanceNormal|#Scale|#Rotation|#Transform|#PosOffset|#Velocity|#TimeScale|#TimeOffset|#PointTime|#CachingType|#SeedId|#GSScale|#GSOrient|#GSOpacity|#MaterialFlags|#MaterialColor|#MaterialOpacity|#MaterialLuminance|#MaterialRoughness|#MaterialShininess}
       enumsOut is Out parameter
    <void>GetAllChannelNames <&string array>namesOut
       namesOut is Out parameter
    <boolean>SetChannelAttribute <integer>channelId <enum>attribute <boolean>state
       attribute enums: {#TransformWithGeometry}
   Actions:
Interfaces: #(<MixinInterface:IAssembly>, <MixinInterface:INodeGIProperties>, <MixinInterface:INode>, <MixinInterface:INodeLayerProperties>, <MixinInterface:INodeBakeProperties>, <MixinInterface:SkinPose>, <MixinInterface:INodeExposureR>, <MixinInterface:INodeBakeProjProperties>, <MixinInterface:INodeDisplayProperties>, <MixinInterface:INodeShadingProperties>)

===== EditPointMod =====
  .instanceDisplay : boolean
  .instanceDisplayType : integer
  .displayLimit : integer
  .viewportLimitEnabled : boolean
  .viewportLimitPercent : float
  .renderLimitEnabled : boolean
  .renderLimitPercent : float
  .displayPoints : boolean
  .displayIcon : boolean
  .iconSize : worldUnits
  .pointSize : float
  .displaySplats : boolean
  .displaySplatPercent : float
  .selectedSplatsOnly : boolean
  .splatDisplayType : integer
  .splatsAffectCamera : boolean
  .splatsAffectShadows : boolean
  .splatsAffectReflections : boolean
  .splatsAffectRefractions : boolean
  .splatsAffectMatteSurfaces : boolean
  .splatsColor : color
  .splatsIntensity : float
  .splatsRGBSpace : integer
  .selectSimilarTo : integer
  .selectSimilarToChannelName : string
  .selectSimilarToNamedSelectionName : string
  .useSoftSelection : boolean
  .softSelectionDistance : worldUnits
  .softSelectionFalloffType : integer
  .instanceNodes : node array
  .instanceTypes : integer array
  Interface: EditPoint
   Properties:
   Methods:
    <boolean>GetPointCount <node>modNode <&integer>countOut
       countOut is Out parameter
    <boolean>AddChannel <string>channelName <enum>dataType <value>defaultValue <node>modNode <&integer>channelIdOut
       dataType enums: {#I8|#I16|#I32|#I64|#U8|#U16|#U32|#U64|#F32|#F64|#Point2|#Point3|#Point4|#Quat|#Matrix2|#Matrix3|#Color24|#Color48|#Color64|#BMMColor24|#BMMColor32|#BMMColor48|#BMMColor64|#BMMColorFloat|#IPoint3}
       channelIdOut is Out parameter
    <boolean>AddStandardChannel <enum>channelEnum <node>modNode <&integer>channelIdOut
       channelEnum enums: {#Selection|#PointDisable|#Positions|#InstanceShape|#Color|#InstanceNormal|#Scale|#Rotation|#Transform|#PosOffset|#Velocity|#TimeScale|#TimeOffset|#PointTime|#CachingType|#SeedId|#GSScale|#GSOrient|#GSOpacity|#MaterialFlags|#MaterialColor|#MaterialOpacity|#MaterialLuminance|#MaterialRoughness|#MaterialShininess}
       channelIdOut is Out parameter
    <boolean>GetChannelId <string>channelName <node>modNode <&integer>channelIdOut
       channelIdOut is Out parameter
    <boolean>GetStandardChannelId <enum>channelEnum <node>modNode <&integer>channelIdOut
       channelEnum enums: {#Selection|#PointDisable|#Positions|#InstanceShape|#Color|#InstanceNormal|#Scale|#Rotation|#Transform|#PosOffset|#Velocity|#TimeScale|#TimeOffset|#PointTime|#CachingType|#SeedId|#GSScale|#GSOrient|#GSOpacity|#MaterialFlags|#MaterialColor|#MaterialOpacity|#MaterialLuminance|#MaterialRoughness|#MaterialShininess}
       channelIdOut is Out parameter
    <boolean>GetChannelProps <integer>channelId <node>modNode <&enum>dataTypeOut <&value>defaultValueOut
       dataTypeOut enums: {#I8|#I16|#I32|#I64|#U8|#U16|#U32|#U64|#F32|#F64|#Point2|#Point3|#Point4|#Quat|#Matrix2|#Matrix3|#Color24|#Color48|#Color64|#BMMColor24|#BMMColor32|#BMMColor48|#BMMColor64|#BMMColorFloat|#IPoint3}
       dataTypeOut is Out parameter
       defaultValueOut is In and Out parameter
    <boolean>DeleteChannel <integer>channelId <node>modNode
    <boolean>AddPoints <point3 array>positions <node>modNode <&integer array>idsOut
       idsOut is In and Out parameter
    <boolean>GetPosition <integer>pointId <node>modNode <&point3>positionOut
       positionOut is Out parameter
    <boolean>GetPositions <integer array>pointIds <node>modNode <&point3 array>positionsOut
       positionsOut is In and Out parameter
    <boolean>SetPosition <integer>pointId <point3>position <node>modNode
    <boolean>SetPositions <integer array>pointIds <point3 array>positions <node>modNode
    <boolean>GetChannelValue <integer>channelId <integer>pointId <node>modNode <&value>valueOut
       valueOut is In and Out parameter
    <boolean>GetChannelValues <integer>channelId <integer array>pointIds <node>modNode <&value array>valuesOut
       valuesOut is In and Out parameter
    <boolean>SetChannelValue <integer>channelId <integer>pointId <value>value <node>modNode
    <boolean>SetChannelValues <integer>channelId <integer array>pointIds <value array>values <node>modNode
    <boolean>GetSelectedIds <node>modNode <&integer array>pointIdsOut
       pointIdsOut is In and Out parameter
    <boolean>SelectIds <integer array>pointIds <boolean>select <node>modNode
    <boolean>InvertSelection <node>modNode
    <boolean>DeletePoints <integer array>pointIds <node>modNode
    <boolean>DisablePoints <integer array>pointIds <node>modNode
    <boolean>EnablePoints <integer array>pointIds <node>modNode
    <boolean>GetAllIds <node>modNode <&integer array>pointIdsOut
       pointIdsOut is Out parameter
    <boolean>GetActiveIds <node>modNode <&integer array>pointIdsOut
       pointIdsOut is In and Out parameter
    <boolean>SelectAllPoints <node>modNode
    <boolean>DeselectAllPoints <node>modNode
    <boolean>AddInstanceNode <node>node <node>modNode <&integer>indexOut
       indexOut is Out parameter
    <boolean>SetPointInstances <integer array>pointIds <integer>instanceIndex <node>modNode
    <boolean>GetStandardChannelEnums <node>modNode <&enum array>enumsOut
       enumsOut enums: {#Selection|#PointDisable|#Positions|#InstanceShape|#Color|#InstanceNormal|#Scale|#Rotation|#Transform|#PosOffset|#Velocity|#TimeScale|#TimeOffset|#PointTime|#CachingType|#SeedId|#GSScale|#GSOrient|#GSOpacity|#MaterialFlags|#MaterialColor|#MaterialOpacity|#MaterialLuminance|#MaterialRoughness|#MaterialShininess}
       enumsOut is Out parameter
    <boolean>GetAllChannelNames <node>modNode <&string array>namesOut
       namesOut is Out parameter
    <boolean>SetChannelAttribute <integer>channelId <enum>attribute <boolean>state <node>modNode
       attribute enums: {#TransformWithGeometry}
   Actions:
Interfaces: #(<MixinInterface:EditPoint>)

===== AffectChannelMod =====
  .operationParams : paramBlock2 array
  .nodeTransformMonitors : maxObject array
  .displayIcon : boolean
  .iconSize : worldUnits
  .displayPoints : boolean
  .pointSize : worldUnits
  .instanceDisplay : boolean
  .displayLimit : integer
  .instanceDisplayType : integer
  .operationNameIndirect : string
  .isOperationActiveIndirect : boolean
  .targetTypeIndirect : integer
  .isInvertedTargetIndirect : boolean
  .targetSoftSelectionTolIndirect : float
  .targetNamedSelectionIndirect : string
  .targetColorIndirect : color
  .targetColorTolIndirect : float
  .useTargetColorHueIndirect : boolean
  .useTargetColorSaturationIndirect : boolean
  .useTargetColorValueIndirect : boolean
  .inputChannelNameIndirect : string
  .affectSourceTypeIndirect : integer
  .affectOperationTypeIndirect : integer
  .affectStrengthIndirect : float
  .affectValueTypeIndirect : integer
  .affectValueIntegerIndirect : integer
  .affectValueFloatIndirect : float
  .affectValuePointXIndirect : float
  .affectValuePointYIndirect : float
  .affectValuePointZIndirect : float
  .affectValueColorIndirect : color
  .affectFieldIndirect : node
  .affectChannelNameIndirect : string
  .outputChannelNameIndirect : string
  .outputChannelTypeIndirect : integer
  .isOutputChannelReplacedIndirect : boolean
  .isOutputChannelInternalIndirect : boolean
  .outputChannelDefaultIntegerIndirect : integer
  .outputChannelDefaultFloatIndirect : float
  .outputChannelDefaultPointXIndirect : float
  .outputChannelDefaultPointYIndirect : float
  .outputChannelDefaultPointZIndirect : float
  .outputChannelDefaultColorIndirect : color
  .conditionTypeIndirect : integer
  .conditionToleranceIndirect : float
  .useConditionPointXIndirect : boolean
  .useConditionPointYIndirect : boolean
  .useConditionPointZIndirect : boolean
  .affectFieldMultiplierIndirect : float
  .operationName : string
  .isOperationActive : boolean
  .targetType : integer
  .isInvertedTarget : boolean
  .targetSoftSelectionTol : float
  .targetNamedSelection : string
  .targetColor : color
  .targetColorTol : float
  .useTargetColorHue : boolean
  .useTargetColorSaturation : boolean
  .useTargetColorValue : boolean
  .inputChannelName : string
  .affectSourceType : integer
  .affectOperationType : integer
  .affectStrength : float
  .affectValueType : integer
  .affectValueInteger : integer
  .affectValueFloat : float
  .affectValuePointX : float
  .affectValuePointY : float
  .affectValuePointZ : float
  .affectValueColor : color
  .affectField : node
  .affectChannelName : string
  .outputChannelName : string
  .outputChannelType : integer
  .isOutputChannelReplaced : boolean
  .isOutputChannelInternal : boolean
  .outputChannelDefaultInteger : integer
  .outputChannelDefaultFloat : float
  .outputChannelDefaultPointX : float
  .outputChannelDefaultPointY : float
  .outputChannelDefaultPointZ : float
  .outputChannelDefaultColor : color
  .conditionType : integer
  .conditionTolerance : float
  .useConditionPointX : boolean
  .useConditionPointY : boolean
  .useConditionPointZ : boolean
  .affectFieldMultiplier : float
  Interface: affectChannelInterface
   Properties:
   Methods:
    <index>AddOperation()
    <boolean>DeleteOperation <index>indexOperation
    <boolean>SetOperationName <&string>operationName <index>indexOperation
       operationName is In and Out parameter
    <index>UpdateOperationOrder <index>indexOperationInit <integer>deltaOperation
    <integer>GetNumberOfOperations()
    <index>GetOperationIndex <&string>operationName
       operationName is In and Out parameter
    <paramBlock2>GetOperationParams <index>indexOperation
    <string>GetOperationName <index>indexOperation
    <boolean>LoadPreset <&string>name
       name is In and Out parameter
    <boolean>SavePreset <&string>name
       name is In and Out parameter
    <boolean>DeletePreset <&string>name
       name is In and Out parameter
   Actions:
Interfaces: #(<MixinInterface:affectChannelInterface>)
OK

```
