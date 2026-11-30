// SPDX-License-Identifier: LicenseRef-VGS-Decoder-Proprietary
// Copyright (c) 2026 Víctor M. Feliz. All rights reserved.
//
// Proprietary VGS Decoder component; not open source.
// Supplied decoder components are free to use, including commercially.
// Integration and redistribution within end-user products are subject to
// the VGS Decoder licence; standalone SDK redistribution is not permitted.
// No ownership or licensing authority is transferred to ScanMeNow,
// The4DScanner or other recipients. See the VGS Decoder LICENSE.md supplied
// with the package for permissions, restrictions and liability terms.

#ifndef VGSDECODER_C_H
#define VGSDECODER_C_H

/**
 * @file vgsdecoder_c.h
 * @brief C API for reading VFGS captures.
 *
 * Intended for callers that are not C++: a plugin ABI, a language binding, or a host that
 * does not link a C++ runtime. It is a thin wrapper over vgsdecoder.h with the same
 * structure: open a capture, query it, seek, read frames.
 *
 * @code
 * vgs_capture *c = vgs_open_file("boxing.vgs");
 * if (!c) { fprintf(stderr, "%s\n", vgs_last_error()); return 1; }
 * vgs_frame frame;
 * if (vgs_set_time(c, 1.5, 1, &frame) == VGS_DEC_OK)
 *   draw(frame.positions, frame.splat_count);
 * vgs_close(c);
 * @endcode
 *
 * Opening a capture authenticates it. The open functions return NULL on any failure; when
 * the file is not authentic (altered, or not signed by the authoring pipeline),
 * vgs_last_error() then reads exactly "invalid 4dgs capture".
 *
 * Pointers inside vgs_frame belong to the capture and are replaced by the next
 * vgs_set_time() on it; copy any data that must persist. Strings returned by this API are
 * UTF-8 and owned by the capture. No C++ exception crosses this interface: failures are
 * reported through return values and vgs_last_error().
 *
 * A vgs_capture must be used from one thread at a time.
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif


/**
 * @def VGS_DECODER_API
 * Export or import attribute of the C API.
 *
 * When VGS_DECODER_SHARED is defined, a shared build exports this interface and nothing
 * else (define VGS_DECODER_BUILD when building the library). The C++ API in vgsdecoder.h
 * is compiled into the library but not exported: it passes std::string and std::vector
 * across the boundary, which requires both sides to be built with the same compiler and
 * runtime. That holds for a static library but not in general for a DLL, so a DLL
 * exposes only this stable C interface. Empty in a static build.
 */
#if defined(VGS_DECODER_SHARED)
#  if defined(_WIN32)
#    if defined(VGS_DECODER_BUILD)
#      define VGS_DECODER_API __declspec(dllexport)
#    else
#      define VGS_DECODER_API __declspec(dllimport)
#    endif
#  else
#    define VGS_DECODER_API __attribute__((visibility("default")))
#  endif
#else
#  define VGS_DECODER_API
#endif

/** Opaque handle to an open, authenticated capture. */
typedef struct vgs_capture vgs_capture;

/** Status codes returned by the functions that report success or failure. */
enum vgs_decoder_status { VGS_DEC_OK = 0, VGS_DEC_ERROR = 1 };

/** One instant. Every array holds splat_count entries of the stated width. */
typedef struct vgs_frame {
  double seconds;          ///< Time of this instant, in seconds.
  uint64_t splat_count;    ///< Records in every array, live or not.
  const float *positions; ///< 3 per splat, xyz.
  const float *rotations; ///< 4 per splat, xyzw.
  const float *scales;    ///< 3 per splat, activated.
  const float *opacities; ///< 1 per splat, activated.
  const float *colors;    ///< 3 per splat, RGB from the SH DC term.
  const float *spherical_harmonics; ///< 3 per coefficient per splat, or NULL.
  int sh_coefficients;    ///< Coefficients per splat in spherical_harmonics: 0, 3, 8 or 15.
  const uint8_t *active;  ///< 1 per splat, non-zero where the record is alive.
  size_t chunk_index;     ///< Index of the chunk this instant came from.
} vgs_frame;

/** One chunk of the timeline. */
typedef struct vgs_chunk_info {
  /** First tick, interval count, splat records, and location of the chunk in the file. */
  uint64_t start_tick, intervals, splats, offset, size;
  float bounds[6];      ///< Box containing every live position: minXYZ then maxXYZ.
  double start_seconds, end_seconds; ///< The chunk's time span, in seconds.
} vgs_chunk_info;

/**
 * Read callback for vgs_open_stream().
 *
 * @param offset     Offset of the first byte.
 * @param size       Number of bytes to read.
 * @param[out] into  Destination; receives exactly @p size bytes.
 * @param user       The pointer passed to vgs_open_stream().
 * @return Non-zero on success; 0 on failure, including a short read.
 */
typedef int (*vgs_read_fn)(uint64_t offset, size_t size, uint8_t *into, void *user);

/** @name Opening and closing */
/** @{ */

/**
 * Opens and authenticates a capture from a file.
 *
 * @param path  File path.
 * @return The capture, or NULL on failure; see vgs_last_error().
 */
VGS_DECODER_API vgs_capture *vgs_open_file(const char *path);
/**
 * Opens and authenticates a capture already in memory. Nothing is copied.
 *
 * @param data  The whole file. Borrowed; must outlive the capture.
 * @param size  Size of @p data in bytes.
 * @return The capture, or NULL on failure; see vgs_last_error().
 */
VGS_DECODER_API vgs_capture *vgs_open_memory(const uint8_t *data, size_t size);
/**
 * Opens and authenticates a capture read through a callback.
 *
 * @param read_fn  Read callback; must stay valid until vgs_close().
 * @param user     Passed unchanged to every call of @p read_fn; must stay valid until
 *                 vgs_close().
 * @param total    The file's size in bytes.
 * @return The capture, or NULL on failure; see vgs_last_error().
 */
VGS_DECODER_API vgs_capture *vgs_open_stream(vgs_read_fn read_fn, void *user, uint64_t total);
/**
 * Closes a capture and releases everything it owns.
 *
 * @param capture  Capture handle.
 */
VGS_DECODER_API void vgs_close(vgs_capture *capture);

/**
 * Describes the most recent failure on the calling thread.
 *
 * @return A NUL-terminated message; never NULL. Valid until the next call into this
 *         library on the same thread.
 */
VGS_DECODER_API const char *vgs_last_error(void);
/** @return The format version this build reads. */
VGS_DECODER_API uint32_t vgs_decoder_format_version(void);
/**
 * Tells whether bytes begin like a capture this build can read (magic and version).
 * Says nothing about whether the file is genuine.
 *
 * @param data  Start of the file; may be NULL.
 * @param size  Bytes available at @p data.
 * @return 1 when they do, 0 otherwise.
 */
VGS_DECODER_API int vgs_looks_like_capture(const uint8_t *data, size_t size);

/** @} */

/**
 * @name Capture metadata
 * Strings are NUL-terminated UTF-8, owned by the capture and valid until vgs_close();
 * empty when unset.
 */
/** @{ */

/**
 * @param capture  Capture handle.
 * @return Catalogue identifier.
 */
VGS_DECODER_API const char *vgs_id(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return Title.
 */
VGS_DECODER_API const char *vgs_title(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return Author.
 */
VGS_DECODER_API const char *vgs_author(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return Project name.
 */
VGS_DECODER_API const char *vgs_project(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return Take name.
 */
VGS_DECODER_API const char *vgs_take(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return Capture studio.
 */
VGS_DECODER_API const char *vgs_studio(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return Copyright notice.
 */
VGS_DECODER_API const char *vgs_copyright(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return Authoring software name.
 */
VGS_DECODER_API const char *vgs_software(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return Authoring software version.
 */
VGS_DECODER_API const char *vgs_software_version(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return Number of tags.
 */
VGS_DECODER_API size_t vgs_tag_count(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @param index    Tag index, less than vgs_tag_count().
 * @return The tag, or "" when @p index is out of range.
 */
VGS_DECODER_API const char *vgs_tag(const vgs_capture *capture, size_t index);

/**
 * @param capture  Capture handle.
 * @return The identifier: 16 raw bytes, owned by the capture.
 */
VGS_DECODER_API const uint8_t *vgs_uuid(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return The identifier as 8-4-4-4-12 lowercase hexadecimal, NUL-terminated. Valid until
 *         the next vgs_uuid_text() call on the same capture.
 */
VGS_DECODER_API const char *vgs_uuid_text(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return Creation time, in milliseconds since the Unix epoch, UTC.
 */
VGS_DECODER_API uint64_t vgs_created_millis(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return Signature algorithm: 1 for Ed25519.
 */
VGS_DECODER_API uint32_t vgs_signature_algorithm(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return Identifier of the signing key.
 */
VGS_DECODER_API uint32_t vgs_signature_key_id(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return Number of bytes covered by the signature.
 */
VGS_DECODER_API uint64_t vgs_signed_bytes(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return The capture's format version.
 */
VGS_DECODER_API uint32_t vgs_version(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return 1 when every attribute's pages are stored without entropy coding, as declared
 *         per attribute in the header; 0 otherwise.
 */
VGS_DECODER_API int vgs_is_uncompressed(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return 1 when the capture was saved lossy (encoding 3: bones and tracks), 0 otherwise.
 *         Packed buffers of a lossy capture require a shader for that encoding.
 */
VGS_DECODER_API int vgs_is_lossy(const vgs_capture *capture);

/** @} */

/** @name Timeline */
/** @{ */

/**
 * @param capture  Capture handle.
 * @return The last time that can be requested, in seconds.
 */
VGS_DECODER_API double vgs_duration(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return Number of frames.
 */
VGS_DECODER_API uint64_t vgs_frame_count(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return Frames per second of the capture's own timebase.
 */
VGS_DECODER_API double vgs_frame_rate(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return Start of the capture on an external timeline, in seconds.
 */
VGS_DECODER_API double vgs_start_seconds(const vgs_capture *capture);
/**
 * Default playback behaviour intended by the author: play once (holding the last frame),
 * loop, or play forward and backward. A player starts the capture this way unless its
 * user chooses otherwise.
 */
enum vgs_playback_mode { VGS_PLAYBACK_ONCE = 0, VGS_PLAYBACK_LOOP = 1, VGS_PLAYBACK_PING_PONG = 2 };
/**
 * @param capture  Capture handle.
 * @return One of vgs_playback_mode.
 */
VGS_DECODER_API int vgs_playback_mode(const vgs_capture *capture);
/**
 * Reserved; not used by any player yet. How the performer moved while captured.
 */
enum vgs_motion_type { VGS_MOTION_IN_PLACE = 0, VGS_MOTION_WALKING = 1 };
/**
 * @param capture  Capture handle.
 * @return Reserved: one of vgs_motion_type.
 */
VGS_DECODER_API int vgs_motion_type(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return Reserved: speed of a walking capture, in its own units per second; 0 in place.
 */
VGS_DECODER_API float vgs_moving_speed(const vgs_capture *capture);
/**
 * Rendering hint bits; unknown bits are ignored.
 *
 * VGS_ANTIALIASED_SPLATS: draw with anti-aliasing compensation (see RenderHint in
 * vgsdecoder.h).
 */
enum vgs_render_hint { VGS_ANTIALIASED_SPLATS = 1 };
/**
 * @param capture  Capture handle.
 * @return A combination of vgs_render_hint bits.
 */
VGS_DECODER_API unsigned vgs_render_hints(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return Spherical harmonic degree, 0 to 3.
 */
VGS_DECODER_API uint32_t vgs_sh_degree(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return Largest number of splat records in any frame.
 */
VGS_DECODER_API uint64_t vgs_max_splats_per_frame(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return Total file size, in bytes.
 */
VGS_DECODER_API uint64_t vgs_file_size(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return 6 doubles, owned by the capture: minXYZ then maxXYZ over every frame.
 */
VGS_DECODER_API const double *vgs_bounds(const vgs_capture *capture);

/**
 * @param capture  Capture handle.
 * @return Number of chunks.
 */
VGS_DECODER_API size_t vgs_chunk_count(const vgs_capture *capture);
/**
 * Describes one chunk.
 *
 * @param capture   Capture handle.
 * @param index     Chunk index, less than vgs_chunk_count().
 * @param[out] out  Receives the description.
 * @return VGS_DEC_OK, or VGS_DEC_ERROR when @p out is NULL or @p index is out of range.
 */
VGS_DECODER_API int vgs_get_chunk(const vgs_capture *capture, size_t index, vgs_chunk_info *out);
/**
 * @param capture  Capture handle.
 * @param seconds  Time in seconds.
 * @return The index of the chunk covering @p seconds, or vgs_chunk_count() when there is
 *         none.
 */
VGS_DECODER_API size_t vgs_chunk_at(const vgs_capture *capture, double seconds);

/** @} */

/** @name Playback */
/** @{ */

/**
 * Decodes the instant at `seconds` and fills `out`.
 *
 * @param capture     Capture handle.
 * @param seconds     Time in seconds; clamped to [0, vgs_duration()].
 * @param include_sh  0 skips the higher-order colour layers, which are most of the work.
 * @param[out] out    Optional; receives the frame. Its pointers belong to the capture and
 *                    are replaced by the next call.
 * @return VGS_DEC_OK, or VGS_DEC_ERROR; see vgs_last_error().
 */
VGS_DECODER_API int vgs_set_time(vgs_capture *capture, double seconds, int include_sh, vgs_frame *out);
/**
 * @param capture  Capture handle.
 * @return The time last requested, after clamping.
 */
VGS_DECODER_API double vgs_time(const vgs_capture *capture);
/**
 * Fills `out` with the instant last decoded, without decoding anything.
 *
 * @param capture   Capture handle.
 * @param[out] out  Receives the frame.
 * @return VGS_DEC_OK, or VGS_DEC_ERROR when @p out is NULL.
 */
VGS_DECODER_API int vgs_current_frame(const vgs_capture *capture, vgs_frame *out);
/**
 * Returns the outward surface normals of the instant last decoded, 3 per splat, unit
 * length.
 *
 * Provided as a function rather than a vgs_frame field, so callers built against the
 * earlier struct layout keep working. Valid as long as the frame's arrays.
 *
 * @param capture  Capture handle.
 * @return The normals, or NULL when the capture carries none or the handle is NULL.
 */
VGS_DECODER_API const float *vgs_frame_normals(const vgs_capture *capture);
/**
 * Drops every decoded chunk and the last decoded frame. Pointers obtained from earlier
 * frames become invalid.
  *
 * @param capture  Capture handle.
 */
VGS_DECODER_API void vgs_release_cache(vgs_capture *capture);

/** @} */

/**
 * Rigid motion of the whole capture at an instant: world = translation + scale *
 * rotate(local).
 *
 * Frames from vgs_set_time() already have the motion applied, harmonics included, so a
 * player that draws those frames needs none of this. It is intended for a renderer that
 * draws the stored attributes itself.
 */
typedef struct vgs_motion {
  double translation[3]; ///< Translation.
  double rotation[4]; ///< Unit quaternion, xyzw.
  double scale;       ///< Uniform scale.
  float matrix[16];   ///< The same transform as a column-major 4x4 model matrix.
} vgs_motion;
/**
 * @param capture  Capture handle.
 * @return 1 when the capture moves as a whole, 0 otherwise.
 */
VGS_DECODER_API int vgs_has_motion(const vgs_capture *capture);
/**
 * Returns the motion at `seconds`; the identity for a capture without motion.
 *
 * For a capture with motion, the chunk at that time must be held, as it is after
 * vgs_set_time() at that time.
 *
 * @param capture   Capture handle.
 * @param seconds   Time in seconds.
 * @param[out] out  Receives the motion.
 * @return VGS_DEC_OK, or VGS_DEC_ERROR; see vgs_last_error().
 */
VGS_DECODER_API int vgs_motion_at(const vgs_capture *capture, double seconds, vgs_motion *out);

/**
 * @name Embedded payloads
 * A capture can carry an audio track, a thumbnail and two independent JSON blocks, and a
 * still (.pgs) a proxy mesh of its subject. Each payload has its own pair of functions,
 * and each checks the bytes against the signed table before returning them.
 *
 * Bytes returned by vgs_audio(), vgs_thumbnail() and vgs_proxy_mesh() share one buffer
 * owned by the capture, valid until the next call to any of these three functions on it
 * or vgs_close(). Strings returned by vgs_metadata_json() and vgs_metadata_json2() share
 * another buffer, valid until the next call to either function on it or vgs_close().
 */
/** @{ */

/** Audio track formats. */
enum vgs_audio_kind { VGS_AUDIO_NONE = 0, VGS_AUDIO_MP3 = 1, VGS_AUDIO_AAC = 2, VGS_AUDIO_OPUS = 3, VGS_AUDIO_WAV = 4 };
/** Thumbnail image formats. */
enum vgs_image_kind { VGS_IMAGE_NONE = 0, VGS_IMAGE_PNG = 1, VGS_IMAGE_JPEG = 2, VGS_IMAGE_WEBP = 3 };

/**
 * @param capture  Capture handle.
 * @return 1 when the capture carries an audio track, 0 otherwise.
 */
VGS_DECODER_API int vgs_has_audio(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return One of vgs_audio_kind; VGS_AUDIO_NONE when absent or unknown.
 */
VGS_DECODER_API int vgs_audio_format(const vgs_capture *capture);
/**
 * Returns the audio track as delivered.
 *
 * @param capture    Capture handle.
 * @param[out] data  Optional; receives the bytes, or NULL when there are none.
 * @param[out] size  Optional; receives their size, 0 when there are none.
 * @return VGS_DEC_OK, or VGS_DEC_ERROR (outputs set to NULL and 0); see vgs_last_error().
 */
VGS_DECODER_API int vgs_audio(vgs_capture *capture, const uint8_t **data, size_t *size);

/**
 * @param capture  Capture handle.
 * @return 1 when the capture carries a thumbnail, 0 otherwise.
 */
VGS_DECODER_API int vgs_has_thumbnail(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return One of vgs_image_kind; VGS_IMAGE_NONE when absent or unknown.
 */
VGS_DECODER_API int vgs_thumbnail_format(const vgs_capture *capture);
/**
 * Returns the thumbnail image bytes.
 *
 * @param capture    Capture handle.
 * @param[out] data  Optional; receives the bytes, or NULL when there are none.
 * @param[out] size  Optional; receives their size, 0 when there are none.
 * @return VGS_DEC_OK, or VGS_DEC_ERROR (outputs set to NULL and 0); see vgs_last_error().
 */
VGS_DECODER_API int vgs_thumbnail(vgs_capture *capture, const uint8_t **data, size_t *size);

/**
 * @param capture  Capture handle.
 * @return 1 when the capture carries a proxy mesh: one glTF 2.0 binary (.glb), in the
 *         capture's space; 0 otherwise.
 */
VGS_DECODER_API int vgs_has_proxy_mesh(const vgs_capture *capture);
/**
 * Returns the proxy mesh (.glb bytes).
 *
 * @param capture    Capture handle.
 * @param[out] data  Optional; receives the bytes, or NULL when there are none.
 * @param[out] size  Optional; receives their size, 0 when there are none.
 * @return VGS_DEC_OK, or VGS_DEC_ERROR (outputs set to NULL and 0); see vgs_last_error().
 */
VGS_DECODER_API int vgs_proxy_mesh(vgs_capture *capture, const uint8_t **data, size_t *size);

/**
 * @param capture  Capture handle.
 * @return 1 when the capture carries the first JSON block, 0 otherwise.
 */
VGS_DECODER_API int vgs_has_metadata_json(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return The free-form JSON block as NUL-terminated UTF-8; "" when there is none or on
 *         failure (see vgs_last_error()).
 */
VGS_DECODER_API const char *vgs_metadata_json(vgs_capture *capture);

/**
 * @param capture  Capture handle.
 * @return 1 when the capture carries the second JSON block, 0 otherwise.
 */
VGS_DECODER_API int vgs_has_metadata_json2(const vgs_capture *capture);
/**
 * @param capture  Capture handle.
 * @return The second JSON block as NUL-terminated UTF-8; "" when there is none or on
 *         failure (see vgs_last_error()).
 */
VGS_DECODER_API const char *vgs_metadata_json2(vgs_capture *capture);

/** @} */

#ifdef __cplusplus
}
#endif
#endif
