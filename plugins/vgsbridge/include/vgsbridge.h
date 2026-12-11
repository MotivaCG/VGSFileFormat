#ifndef VGSBRIDGE_H
#define VGSBRIDGE_H

/**
 * @file vgsbridge.h
 * @brief C API for playing VGS captures inside a host application that pulls frames.
 *
 * vgsbridge is the native component a host integration loads to play captures, and the
 * boundary between the closed VGS code and the integration's own code: everything that
 * reads the format is behind this small C interface, and the integration only calls it
 * and copies what it returns. An integration that must be free software, such as a plugin
 * for a GPL host, remains entirely its own source while using this separately supplied
 * library under the VGS Decoder licence (see LICENSE.md beside this folder).
 *
 * The decoder produces one instant at a time and belongs to one thread. A host typically
 * requests a frame on its main thread when the playhead moves and needs it immediately;
 * decoding it there would consume the whole frame budget, and a chunk boundary would
 * stall playback for about a fifth of a second. Each player therefore decodes on threads
 * of its own: two lanes, one for even chunks and one for odd chunks. While one lane
 * evaluates the frames the host has scheduled into a small ring of slots, the other
 * decompresses the next chunk before playback reaches it. Two chunks are held decoded.
 *
 * @code
 * vgsb_player *p = vgsb_open("boxing.vgs", 1, 4, 0);
 * double next[] = {t, t + dt, t + 2 * dt, t + 3 * dt};
 * vgsb_schedule(p, next, 4);             // upcoming requests, soonest first
 * vgsb_frame frame;
 * if (vgsb_acquire(p, t, 250, &frame) == VGSB_OK) {
 *   upload(frame.positions, frame.rotations, ...);
 *   vgsb_release(p);                     // the slot can be refilled
 * }
 * @endcode
 *
 * Frames use a plain, host-independent layout of flat float arrays, which an integration
 * copies into its own attributes or reshapes while copying:
 *
 *   - records that are not alive at the instant are omitted, and `count` is the number
 *     remaining, so a dead record with zero scale never stretches the range of a host that
 *     quantises attributes over every point;
 *   - rotations are unit quaternions in wxyz order;
 *   - `radiance` is the spherical harmonic DC term followed by the activated opacity;
 *   - `sh` is one plane of 3 * count floats per coefficient, plane k holding coefficient k
 *     of every record.
 *
 * Scales and opacities are activated, not stored as logarithms and logits.
 *
 * Several players can run side by side, one per capture in the scene, each with its own
 * lanes. Every function is safe to call from any one thread at a time per player, such as
 * a host's main thread, or its render thread while rendering. vgsb_last_error() is
 * per thread.
 *
 * @par Integrations
 * The Blender add-on loads the shared library through this C interface, as does the
 * Unreal plugin, which plays packed (see vgsb_open_packed()) and evaluates on the GPU. The
 * Houdini plugin compiles the same player into its SOP with VGSBRIDGE_STATIC defined.
 */

#include <stddef.h>
#include <stdint.h>

/**
 * @def VGSB_API
 * Export or import attribute of the API. Empty when VGSBRIDGE_STATIC is defined, for a
 * library compiled into another module (as the Houdini plugin does). Define
 * VGSBRIDGE_BUILD when building the shared library.
 */
#if defined(VGSBRIDGE_STATIC)
#  define VGSB_API
#elif defined(_WIN32)
#  ifdef VGSBRIDGE_BUILD
#    define VGSB_API __declspec(dllexport)
#  else
#    define VGSB_API __declspec(dllimport)
#  endif
#else
#  define VGSB_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Version of this interface. Incremented whenever a struct below or a signature changes,
 * so that an outdated integration refuses to load a newer library rather than misread its
 * structs. Compare with vgsb_api_version().
 */
#define VGSB_API_VERSION 7

/** Opaque player handle. */
typedef struct vgsb_player vgsb_player;

/** Status codes. */
enum vgsb_status { VGSB_OK = 0, VGSB_TIMEOUT = 1, VGSB_ERROR = -1 };

/** Descriptive information about a capture. Strings are UTF-8 and live as long as the player. */
typedef struct vgsb_info {
  double duration;      ///< The last time that can be requested, in seconds.
  double frame_rate;    ///< Frames per second of the capture's own timebase.
  double start_seconds; ///< Start on an external timeline, in seconds.
  double bounds[6];     ///< minXYZ then maxXYZ over every frame.
  uint64_t frame_count; ///< Number of frames.
  uint64_t max_splats;  ///< Largest number of splat records in any frame.
  uint32_t sh_degree;   ///< Spherical harmonic degree, 0 to 3.
  int32_t sh_coefficients; ///< 0, 3, 8 or 15: coefficients a frame carries with harmonics enabled.
  int32_t playback_mode;   ///< Default playback behaviour: 0 once, 1 loop, 2 ping-pong.
  /** Title, author, project, take, studio, copyright, catalogue ID and UUID text. */
  const char *title, *author, *project, *take, *studio, *copyright, *id, *uuid;
} vgsb_info;

/**
 * One decoded instant. The arrays belong to the player and remain valid until
 * vgsb_release(), the next vgsb_acquire() or vgsb_close() on it.
 */
typedef struct vgsb_frame {
  double seconds;          ///< Time of the instant, in seconds.
  uint64_t count;          ///< Live splats; every array is sized by this.
  int32_t sh_coefficients; ///< Planes in `sh`; 0 when decoded without harmonics.
  int32_t reserved;        ///< Reserved; 0.
  const float *positions;  ///< 3 per splat, xyz.
  const float *rotations;  ///< 4 per splat, wxyz, normalised.
  const float *scales;     ///< 3 per splat, activated.
  const float *radiance;   ///< 4 per splat: DC RGB, activated opacity.
  const float *sh;         ///< sh_coefficients planes of 3 * count floats.
  const float *normals;    ///< 3 per splat, outward, unit length; NULL when the capture has none.
} vgsb_frame;

/**
 * Handle to a static (.pgs) capture imported once with vgsb_open_still(), without
 * playback threads or a player. Independent of the player API and its structs.
 */
typedef struct vgsb_still vgsb_still;
/**
 * Imports a static (.pgs) capture.
 *
 * Rejects captures with more than one frame. The frame and the optional authenticated
 * GLB proxy mesh belong to the returned handle until vgsb_close_still().
 *
 * @param path_utf8        File path, UTF-8.
 * @param[out] out         Receives the frame.
 * @param[out] proxy_glb   Receives the proxy mesh bytes, or NULL when there is none.
 * @param[out] proxy_size  Receives the proxy mesh size, 0 when there is none.
 * @return The handle, or NULL on failure, with the outputs cleared; see vgsb_last_error().
 *         All arguments are required.
 */
VGSB_API vgsb_still *vgsb_open_still(const char *path_utf8, vgsb_frame *out,
                                   const uint8_t **proxy_glb, size_t *proxy_size);
/**
 * Releases a still and its frame and proxy mesh.
 *
 * @param still  Handle from vgsb_open_still(); NULL is ignored.
 */
VGSB_API void vgsb_close_still(vgsb_still *still);

/** @return The interface version of the library: VGSB_API_VERSION as it was built. */
VGSB_API int vgsb_api_version(void);

/** @return Why the last call on the calling thread failed. */
VGSB_API const char *vgsb_last_error(void);

/**
 * Opens and authenticates a capture and starts its decoding lanes.
 *
 * @param path_utf8   File path, UTF-8.
 * @param include_sh  Non-zero for frames with spherical harmonics.
 * @param slots       Number of decoded frames held at once, the one being shown included;
 *                    2 to 64 (other values are clamped).
 * @param threads     Number of cores a chunk decode may use; 0 for half of the hardware
 *                    threads. See vgsb_set_parallel_for().
 * @return The player, or NULL on failure; see vgsb_last_error().
 */
VGSB_API vgsb_player *vgsb_open(const char *path_utf8, int include_sh, int slots, int threads);
/**
 * Stops the player's lanes and releases it. Retained packed chunks remain valid. NULL is
 * ignored.
 *
 * @param player  Player handle.
 */
VGSB_API void vgsb_close(vgsb_player *player);

/**
 * Copies the capture's information.
 *
 * @param player    Player handle.
 * @param[out] out  Receives the information.
 * @return VGSB_OK, or VGSB_ERROR when the player or @p out is NULL.
 */
VGSB_API int vgsb_get_info(const vgsb_player *player, vgsb_info *out);

/**
 * Rendering hint bit 0: the capture was trained with anti-aliasing, so a renderer that
 * widens a splat to a pixel lowers its opacity by sqrt(det before / det after).
 */
#define VGSB_HINT_ANTIALIASED 1u
/**
 * Returns how the capture is meant to be drawn: the header's renderHints bits (FORMAT.md);
 * see VGSB_HINT_ANTIALIASED. Provided as a function rather than a vgsb_info field so that
 * the struct and VGSB_API_VERSION remain unchanged.
 *
 * @param player  Player handle.
 * @return The hint bits; 0 for a NULL player.
 */
VGSB_API uint32_t vgsb_render_hints(const vgsb_player *player);

/**
 * Sets the times the host expects to request, soonest first, replacing the previous
 * schedule. Times are clamped to [0, duration].
 *
 * The first `slots` times are decoded ahead into slots; for the rest, only their chunks
 * are decompressed ahead of time, which keeps a chunk boundary from stalling playback.
 *
 * @param player   Player handle.
 * @param seconds  Times in seconds.
 * @param count    Number of entries in @p seconds.
 */
VGSB_API void vgsb_schedule(vgsb_player *player, const double *seconds, int count);

/**
 * Acquires the frame at `seconds`, waiting up to `timeout_ms` for it.
 *
 * On VGSB_TIMEOUT the frame is left untouched and the request stands: the frame keeps
 * being decoded and a later call obtains it. Acquiring releases the previously acquired
 * frame.
 *
 * @param player      Player handle.
 * @param seconds     Time in seconds; clamped to [0, duration].
 * @param timeout_ms  Maximum wait in milliseconds; negative waits indefinitely.
 * @param[out] out    Receives the frame.
 * @return VGSB_OK, VGSB_TIMEOUT, or VGSB_ERROR (NULL arguments, a packed player, or a
 *         decoding failure; see vgsb_last_error()).
 */
VGSB_API int vgsb_acquire(vgsb_player *player, double seconds, double timeout_ms, vgsb_frame *out);

/**
 * As vgsb_acquire(), but when `seconds` is not ready by the timeout, accepts the ready
 * frame nearest to it among those past `after` (the frame on screen, excluded) on the way
 * to `seconds`, in either direction of play; `out->seconds` reports which.
 *
 * Intended for a machine that cannot decode every frame in time, which with several
 * captures playing eventually applies to any machine. When the exact frame is requested,
 * such a capture decodes each frame just after the playhead has passed it and shows
 * almost none; accepting a late frame shows every frame it manages to decode, at a lower
 * rate.
 *
 * @param player      Player handle.
 * @param seconds     Time in seconds; clamped to [0, duration].
 * @param after       Time of the frame on screen.
 * @param timeout_ms  Maximum wait in milliseconds; negative waits indefinitely.
 * @param[out] out    Receives the frame.
 * @return VGSB_OK, VGSB_TIMEOUT when no acceptable frame is ready, or VGSB_ERROR.
 */
VGSB_API int vgsb_acquire_between(vgsb_player *player, double seconds, double after, double timeout_ms,
                                  vgsb_frame *out);

/**
 * Releases the acquired frame, so its slot may be refilled.
 *
 * @param player  Player handle.
 */
VGSB_API void vgsb_release(vgsb_player *player);

/**
 * Sets whether frames carry spherical harmonics. Changing it discards what is decoded
 * ahead.
 *
 * @param player      Player handle.
 * @param include_sh  Non-zero to include them.
 */
VGSB_API void vgsb_set_include_sh(vgsb_player *player, int include_sh);

/**
 * Sets the fraction of splats frames carry, for a lighter viewport. 1, the default, keeps
 * every splat.
 *
 * The retained splats are selected by a hash of each record's index, so the selection
 * stays stable from frame to frame within a chunk rather than flickering; it changes at
 * chunk boundaries, where the records themselves change. Retained splats have their
 * opacity raised to 1 - (1 - opacity)^(1 / density), which keeps the total opacity where
 * splats overlap close to the original, so a thinned capture does not become translucent.
 * Changing the density discards what is decoded ahead.
 *
 * @param player   Player handle.
 * @param density  0.01 to 1; values outside the range are clamped.
 */
VGSB_API void vgsb_set_density(vgsb_player *player, float density);

/**
 * Sets how many decoded chunks each lane keeps besides the one it is on, and a ceiling on
 * the memory they may use together.
 *
 * 0 chunks, the default, keeps only the chunk being played, which is all that playing one
 * timeline needs. A host that requests instants across the whole capture at once (copies
 * of it at different times) should keep them all, or it decodes a chunk again on every
 * frame.
 *
 * @param player     Player handle.
 * @param chunks     Chunks to keep per lane; negative values are treated as 0.
 * @param max_bytes  Ceiling in bytes; 0 for none.
 */
VGSB_API void vgsb_set_cache(vgsb_player *player, int chunks, uint64_t max_bytes);

/**
 * Task callback passed to a vgsb_parallel_for.
 *
 * @param context  The context passed to the parallel-for.
 * @param index    Task index.
 */
typedef void (*vgsb_task)(void *context, size_t index);
/**
 * Host parallel-for: must call `task(context, i)` once for every i from 0 to count - 1, on
 * any threads, the calling one included, and return when all have finished. Tasks do not
 * throw and do not wait on each other, so a scheduler that runs them inline is valid. The
 * calling thread is always one of the bridge's lanes, never a host thread.
 *
 * @param host     The pointer passed to vgsb_set_parallel_for().
 * @param count    Number of tasks.
 * @param task     Task callback.
 * @param context  Passed unchanged to @p task.
 */
typedef void (*vgsb_parallel_for)(void *host, size_t count, vgsb_task task, void *context);
/**
 * Sets where players run their parallel decoding work.
 *
 * By default, every player in the process shares one pool of worker threads, one per
 * hardware thread, created when the first player opens and stopped when the last one
 * closes; each lane also works on its own tasks. A host with a task system of its own
 * (game engines typically keep a worker on every core) can install it here instead, so
 * every capture in the scene shares the host's workers and the host decides how cores are
 * used. In both cases `threads` in vgsb_open() is the number of pieces a batch of work is
 * split into.
 *
 * Applies to players opened after the call; players already open keep their setting.
 * NULL restores the default pool. `run` and `host` must remain valid while any player
 * opened with them is open.
 *
 * @param run   Host parallel-for, or NULL.
 * @param host  Passed unchanged to @p run.
 */
VGSB_API void vgsb_set_parallel_for(vgsb_parallel_for run, void *host);

/**
 * @name Packed playback
 *
 * Evaluating a frame (turning a chunk's compressed attributes into the position,
 * rotation, scale, colour and harmonics of every splat at one instant) is most of the CPU
 * cost of playback: about 22 ms of a 26 ms frame for a quarter of a million splats, plus
 * the memory traffic of writing every splat out. A host that draws on a GPU with compute
 * support can perform that step in a shader, at negligible cost, leaving the CPU to
 * decompress each chunk once, regardless of the frame rate and the number of captures
 * playing.
 *
 * A player opened with vgsb_open_packed() returns chunks instead of frames: the arrays the
 * shader reads, built once per chunk on the lanes, and per frame only the position of the
 * instant within its chunk and the chunk's shared tables evaluated at that instant (the
 * basis, at most a few hundred kilobytes). The shader-side layout is that of the VGS
 * editor's packed viewport and the web viewer; the Unreal plugin's VGSPacked.usf is one
 * implementation.
 */
/** @{ */

/** One packed chunk: the arrays a shader reads. */
typedef struct vgsb_packed_chunk {
  /**
   * Unique for every chunk this library packs, across all players: a host that keeps the
   * chunk it uploaded last uploads again only when this changes.
   */
  uint64_t serial;
  uint64_t chunk_index;     ///< Index of the chunk in the capture.
  uint64_t splats;          ///< Every record of the chunk, alive or not at a given instant.
  uint64_t samples, intervals; ///< Samples and intervals of the chunk.
  int32_t sh_planes;        ///< 0, 1, 3 or 5 words of three coefficients' indices.
  int32_t sh_coefficients;  ///< 0, 3, 8 or 15.
  int32_t group_count;      ///< Up to 8.
  int32_t basis_texels;     ///< RGBA texels in a frame's basis.
  int32_t basis_offset[4];  ///< Start of each table in the basis: position, colour, opacity, rotation.
  /**
   * Static and temporal SH codebook entries, and the strides of the base colour and
   * opacity tables.
   */
  uint64_t entries_static, entries_temporal, sh0_stride, opacity_stride;
  float group_a[32];        ///< Per group: end index, flags, position min, max.
  float group_b[32];        ///< Per group: first per-sample position and rotation word.

  const uint32_t *splat_a, *splat_b, *splat_c; ///< 4 words per splat each.
  const uint32_t *sh_static, *sh_temporal;     ///< sh_planes * splats words, plane-major.
  const uint32_t *position_terms;   ///< Pairs: dictionary entry, float weight bits.
  const uint32_t *rotation_terms;   ///< Dictionary entries.
  const uint32_t *position_samples; ///< Pairs: one packed 64-bit position per sample.
  const uint32_t *rotation_samples; ///< One packed quaternion per sample.
  const float *books;               ///< RGBA per codebook entry: static, then temporal.
  const float *luts;                ///< 256 pairs: scale, base colour.
  /** Sizes of the arrays above, in words or floats. */
  uint64_t sh_words, position_term_words, rotation_term_words, position_sample_words,
      rotation_sample_words, book_floats, lut_floats;
  uint64_t bytes;                   ///< Total size of every array, normals included: the cost of uploading the chunk.
  /**
   * One word per splat when the capture carries normals, else NULL: the format's two code
   * bytes in the low 16 bits with bit 16 set, or 0 for a splat without a normal. The code
   * is in the splat's own axes ordered by its scale indices (the fourth word of splat_a),
   * as FORMAT.md (Normals) and vgs::decodeNormal read it; rotate the result by the splat's
   * rotation at the instant. Placed after `bytes`, which includes it, so the preceding
   * fields keep their offsets.
   */
  const uint32_t *normals;
  uint64_t normal_words;            ///< Number of words in `normals`.
  /**
   * Since interface version 6. 0, or 3 for a lossy capture (FORMAT.md, Encoding 3: bones
   * and tracks), whose chunks fill none of the per-splat arrays above. Instead they carry,
   * per track, 16 words in `tracks` (editor/packedchunk.h, PackedChunk::trackWords,
   * describes them); every spline's coefficients in `track_coefs`; the SH palette in
   * `books` (one RGBA texel per entry and coefficient); and per frame the bones' poses as
   * the basis: `bones` rotations (xyzw) from basis_offset[0], then `bones` origins from
   * basis_offset[1].
   */
  int32_t encoding;
  /** Degree and knot spacing of the rotation, opacity and colour splines, in that order. */
  int32_t track_splines[6];
  int32_t reserved_tracks;          ///< Reserved.
  uint64_t bones;                   ///< Number of bones.
  const uint32_t *tracks;           ///< 16 words per track.
  const float *track_coefs;         ///< Spline coefficients.
  uint64_t track_words, track_coef_floats; ///< Sizes of `tracks` and `track_coefs`.
  /**
   * Since interface version 7. The chunk's clusters (FORMAT.md, Clusters): neighbouring
   * splats, each cluster with the box their live positions stay in over the chunk, for
   * culling, binning and sorting boxes instead of splats. `cluster_records` lists every
   * splat once, cluster by cluster: a host that evaluates splat cluster_records[i] into
   * slot i of its own buffer has every cluster in one contiguous range there. 0 and NULL
   * for a capture written without clusters.
   */
  uint64_t clusters;
  const uint32_t *cluster_ranges;  ///< 2 words per cluster: first entry in `cluster_records`, count.
  const float *cluster_bounds;     ///< 6 floats per cluster: minXYZ then maxXYZ; min above max when empty.
  const uint32_t *cluster_records; ///< `splats` words when there are clusters.
} vgsb_packed_chunk;

/** One packed instant. */
typedef struct vgsb_packed_frame {
  double seconds;                  ///< Time of the instant, in seconds.
  const vgsb_packed_chunk *chunk;  ///< The chunk the instant falls in.
  uint32_t frame;   ///< The sample the instant starts from.
  float alpha;      ///< Fraction towards the next sample, 0 to 1.
  float normalized; ///< The instant as a fraction of the chunk, for per-sample positions.
  int32_t reserved; ///< Reserved; 0.
  const float *basis; ///< chunk->basis_texels RGBA texels.
} vgsb_packed_frame;

/**
 * Opens a capture for packed playback. Uses the same lanes and threads as vgsb_open() and
 * the same vgsb_schedule(); frames come from vgsb_acquire_packed(), and vgsb_acquire() is
 * refused. vgsb_set_density() has no effect: a shader thins splats itself.
 *
 * @param path_utf8   File path, UTF-8.
 * @param include_sh  Non-zero to pack spherical harmonics.
 * @param threads     As for vgsb_open().
 * @return The player, or NULL on failure; see vgsb_last_error().
 */
VGSB_API vgsb_player *vgsb_open_packed(const char *path_utf8, int include_sh, int threads);

/**
 * Acquires the instant at `seconds`, waiting up to `timeout_ms` for its chunk to be
 * packed.
 *
 * The chunk and the basis remain valid until the next vgsb_acquire_packed(),
 * vgsb_release() or vgsb_close() on the player. To keep the chunk longer, for example
 * for a renderer that uploads it later on another thread, retain it with
 * vgsb_retain_chunk().
 *
 * @param player      Player handle.
 * @param seconds     Time in seconds; clamped to [0, duration].
 * @param timeout_ms  Maximum wait in milliseconds; negative waits indefinitely.
 * @param[out] out    Receives the instant.
 * @return VGSB_OK, VGSB_TIMEOUT, or VGSB_ERROR (NULL arguments, a player not opened with
 *         vgsb_open_packed(), or a decoding failure; see vgsb_last_error()).
 */
VGSB_API int vgsb_acquire_packed(vgsb_player *player, double seconds, double timeout_ms,
                                 vgsb_packed_frame *out);

/**
 * Keeps a chunk beyond the lifetime vgsb_acquire_packed() guarantees. May be called from
 * any thread; a retained chunk outlives the player that packed it. NULL is ignored.
 *
 * @param chunk  Chunk from vgsb_acquire_packed().
 */
VGSB_API void vgsb_retain_chunk(const vgsb_packed_chunk *chunk);
/**
 * Releases a chunk retained with vgsb_retain_chunk(). May be called from any thread.
 * NULL is ignored.
 *
 * @param chunk  Chunk retained with vgsb_retain_chunk().
 */
VGSB_API void vgsb_release_chunk(const vgsb_packed_chunk *chunk);

/** @} */

#ifdef __cplusplus
}
#endif
#endif
