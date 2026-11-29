#ifndef MINTSKINRECOVERY_H
#define MINTSKINRECOVERY_H

#include "mintfile.h"

// Optional material-specific colour recovery. Requires positions in metres.
// Returns RGB deltas; opacity, geometry and directional shading are not changed.
bool mintSkinRecovery(const MintFrame& original, const MintFrame& corrected,
                      QVector<float>* deltas, const MintProgressFn& progress);

// The magenta fringe of captures trained against green: translucent splats at the edge
// of hair and cloth whose green sits below their red and blue, which from the side pile
// up into a halo. Each takes the colour of the clean, opaque splats around it; one among
// mostly magenta neighbours is a magenta object and is left alone, one with no opaque
// neighbours at all goes grey. Opaque splats are not touched. `frame` holds the colours
// as they will be shown (after the despill). Requires positions in metres. Returns RGB
// deltas; opacity, geometry and directional shading are not changed.
bool mintFringeRecovery(const MintFrame& frame, QVector<float>* deltas, const MintProgressFn& progress);

#endif
