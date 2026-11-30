// SPDX-License-Identifier: LicenseRef-VGS-Encoder-Proprietary
// Copyright (c) 2026 Víctor M. Feliz. All rights reserved.
//
// Proprietary software owned by Víctor M. Feliz.
// ScanMeNow and The4DScanner are licensed for internal use only.
// No ownership, sale, redistribution, sublicensing or modification rights
// are granted. All other rights remain reserved to the copyright holder.
// See ../../LICENSE.md for the limited use grant and applicable terms.
// Other uses require prior written authorisation, subject to mandatory law.

#ifndef VGSENCODER_C_H
#define VGSENCODER_C_H

/**
 * @file vgsencoder_c.h
 * @brief C API for writing VFGS captures.
 *
 * Intended for callers that are not C++: a plugin ABI, a language binding, or a host that
 * does not link a C++ runtime. It is a thin wrapper over vgsencoder.h with the same
 * structure: create an encoder, set fields, run it.
 *
 * @code
 * vgs_encoder *e = vgs_encoder_create();
 * vgs_encoder_set_input_file(e, "boxing.mint");
 * vgs_encoder_set_coding(e, VGS_CODING_COMPRESSED);
 * if (vgs_encoder_write(e, "boxing.vgs") != VGS_OK)
 *   fprintf(stderr, "%s\n", vgs_encoder_last_error(e));
 * vgs_encoder_destroy(e);
 * @endcode
 *
 * Strings are UTF-8 and are copied on input; a NULL string is treated as empty. Pointers
 * returned by this interface belong to the encoder and stay valid until the next call on
 * it or until it is destroyed. No C++ exception crosses this interface.
 *
 * Use an encoder from one thread at a time; only vgs_encoder_cancel() may be called from
 * another thread.
 */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif


/**
 * @def VGS_ENCODER_API
 * Export or import attribute of the C API.
 *
 * When VGS_ENCODER_SHARED is defined, a shared build exports this interface and nothing
 * else (define VGS_ENCODER_BUILD when building the library). The C++ API in vgsencoder.h
 * is compiled into the library but not exported: it passes std::string and std::vector
 * across the boundary, which requires both sides to be built with the same compiler and
 * runtime. That holds for a static library but not in general for a DLL, so a DLL
 * exposes only this stable C interface. Empty in a static build.
 */
#if defined(VGS_ENCODER_SHARED)
#  if defined(_WIN32)
#    if defined(VGS_ENCODER_BUILD)
#      define VGS_ENCODER_API __declspec(dllexport)
#    else
#      define VGS_ENCODER_API __declspec(dllimport)
#    endif
#  else
#    define VGS_ENCODER_API __attribute__((visibility("default")))
#  endif
#else
#  define VGS_ENCODER_API
#endif

/** Opaque encoder handle. */
typedef struct vgs_encoder vgs_encoder;

/** Status codes. */
enum vgs_encoder_status {
  VGS_OK = 0,        ///< Success.
  VGS_ERROR = 1,     ///< Failure; see vgs_encoder_last_error().
  VGS_CANCELLED = 2  ///< The progress callback or vgs_encoder_cancel() stopped the encode.
};

/** Page storage. */
enum vgs_coding {
  VGS_CODING_COMPRESSED = 0,   ///< Entropy coded.
  VGS_CODING_UNCOMPRESSED = 1  ///< Pages stored as is; still a .vgs.
};

/** Audio track formats. */
enum vgs_audio_format { VGS_AUDIO_MP3 = 1, VGS_AUDIO_AAC = 2, VGS_AUDIO_OPUS = 3, VGS_AUDIO_WAV = 4 };
/** Thumbnail image formats. */
enum vgs_image_format { VGS_IMAGE_PNG = 1, VGS_IMAGE_JPEG = 2, VGS_IMAGE_WEBP = 3 };

/**
 * Progress callback, called on the thread running the encode.
 *
 * @param percent  Progress, 0 to 100.
 * @param stage    Short description of the current step.
 * @param user     The pointer passed to vgs_encoder_set_progress().
 * @return 0 to cancel the encode, non-zero to continue.
 */
typedef int (*vgs_progress_fn)(int percent, const char *stage, void *user);

/** @name Lifetime */
/** @{ */

/** @return A new encoder with default settings, or NULL when allocation fails. */
VGS_ENCODER_API vgs_encoder *vgs_encoder_create(void);
/**
 * Destroys an encoder and everything it owns.
 *
 * @param encoder  Encoder handle.
 */
VGS_ENCODER_API void vgs_encoder_destroy(vgs_encoder *encoder);

/** @return The format version this build writes. */
VGS_ENCODER_API uint32_t vgs_format_version(void);

/** @} */

/** @name Input */
/** @{ */

/**
 * Sets the MINT capture to convert. The file is only checked for readability here; it is
 * read when the encode runs.
 *
 * @param encoder  Encoder handle.
 * @param path     File path.
 * @return VGS_OK, or VGS_ERROR when the file cannot be opened.
 */
VGS_ENCODER_API int vgs_encoder_set_input_file(vgs_encoder *encoder, const char *path);
/**
 * Sets the MINT capture to convert from memory.
 *
 * @param encoder  Encoder handle.
 * @param data     The .mint bytes. Borrowed; must outlive the encode.
 * @param size     Size of @p data in bytes.
 */
VGS_ENCODER_API void vgs_encoder_set_input_memory(vgs_encoder *encoder, const uint8_t *data, size_t size);

/** @} */

/** @name Output settings */
/** @{ */

/**
 * Sets the page storage.
 *
 * @param encoder  Encoder handle.
 * @param coding   One of vgs_coding; any value other than VGS_CODING_UNCOMPRESSED selects
 *                 VGS_CODING_COMPRESSED.
 */
VGS_ENCODER_API void vgs_encoder_set_coding(vgs_encoder *encoder, int coding);
/**
 * Sets the highest spherical harmonic degree to keep.
 *
 * @param encoder  Encoder handle.
 * @param degree   0 to 3; higher values are clamped to 3.
 */
VGS_ENCODER_API void vgs_encoder_set_sh_degree(vgs_encoder *encoder, uint32_t degree);
/**
 * Sets the number of chunk workers.
 *
 * @param encoder  Encoder handle.
 * @param threads  0: automatic, up to eight hardware threads; 1: serial; 2 to 64: explicit
 *                 limit. A value above 64 makes the encode fail.
 */
VGS_ENCODER_API void vgs_encoder_set_chunk_threads(vgs_encoder *encoder, uint32_t threads);
/**
 * Sets the estimated concurrent chunk working set; default 8 GiB. An oversized chunk runs
 * alone.
 *
 * @param encoder  Encoder handle.
 * @param bytes    Budget in bytes.
 */
VGS_ENCODER_API void vgs_encoder_set_chunk_memory_budget(vgs_encoder *encoder, uint64_t bytes);
/**
 * Sets where the capture begins on an external timeline.
 *
 * @param encoder  Encoder handle.
 * @param tick     Start, in ticks.
 */
VGS_ENCODER_API void vgs_encoder_set_start_tick(vgs_encoder *encoder, uint64_t tick);
/**
 * Default playback behaviour: play once (holding the last frame), loop, or play forward
 * and backward.
 */
enum vgs_playback_mode_setting {
  VGS_ENCODE_PLAYBACK_ONCE = 0,     ///< Play once and hold the last frame.
  VGS_ENCODE_PLAYBACK_LOOP = 1,     ///< Loop (default).
  VGS_ENCODE_PLAYBACK_PING_PONG = 2 ///< Play forward and backward.
};
/**
 * Sets the default playback behaviour. Loop unless set.
 *
 * @param encoder  Encoder handle.
 * @param mode     One of vgs_playback_mode_setting; other values are ignored.
 */
VGS_ENCODER_API void vgs_encoder_set_playback_mode(vgs_encoder *encoder, int mode);
/**
 * Reserved; not read by any reader yet. How the performer moved while captured: in place
 * (the default) or walking.
 */
enum vgs_motion_type_setting { VGS_ENCODE_MOTION_IN_PLACE = 0, VGS_ENCODE_MOTION_WALKING = 1 };
/**
 * Reserved: sets how the performer moved while captured.
 *
 * @param encoder  Encoder handle.
 * @param type     One of vgs_motion_type_setting; other values are ignored.
 */
VGS_ENCODER_API void vgs_encoder_set_motion_type(vgs_encoder *encoder, int type);
/**
 * Reserved: sets the speed of a walking capture. 0 by default.
 *
 * @param encoder  Encoder handle.
 * @param speed    Speed, in the capture's own units per second.
 */
VGS_ENCODER_API void vgs_encoder_set_moving_speed(vgs_encoder *encoder, float speed);
/** Rendering hint bits. */
enum vgs_render_hint_setting { VGS_ENCODE_ANTIALIASED_SPLATS = 1 };
/**
 * Sets the rendering hints.
 *
 * @param encoder  Encoder handle.
 * @param hints    A combination of vgs_render_hint_setting bits.
 */
VGS_ENCODER_API void vgs_encoder_set_render_hints(vgs_encoder *encoder, unsigned hints);
/**
 * Sets the target rows per page, rounded to complete coding blocks.
 *
 * @param encoder  Encoder handle.
 * @param rows     1024 to 1048576; default 65536. A value outside the range makes the
 *                 encode fail.
 */
VGS_ENCODER_API void vgs_encoder_set_page_rows(vgs_encoder *encoder, uint32_t rows);
/**
 * Enables the experimental lossless size search: slower encode, no decode speed
 * guarantee. Disabled by default.
 *
 * @param encoder  Encoder handle.
 * @param enabled  Non-zero to enable.
 */
VGS_ENCODER_API void vgs_encoder_set_entropy_search(vgs_encoder *encoder, int enabled);
/**
 * Enables the experimental split of temporal SH into smaller pages; decoder memory use
 * may grow. Disabled by default.
 *
 * @param encoder  Encoder handle.
 * @param enabled  Non-zero to enable.
 */
VGS_ENCODER_API void vgs_encoder_set_temporal_sh_page_split(vgs_encoder *encoder, int enabled);
/**
 * Stores splats in spatial order within each group: about 2% smaller. Enabled by default.
 *
 * @param encoder  Encoder handle.
 * @param enabled  0 to keep the source order.
 */
VGS_ENCODER_API void vgs_encoder_set_spatial_order(vgs_encoder *encoder, int enabled);

/** @} */

/**
 * @name Metadata
 * Each setter takes a UTF-8 string of at most 1024 bytes, copied on input; NULL is treated
 * as empty.
 */
/** @{ */

/**
 * Sets the catalogue identifier. Defaults to the input file's name.
 *
 * @param encoder  Encoder handle.
 * @param id       Catalogue identifier.
 */
VGS_ENCODER_API void vgs_encoder_set_id(vgs_encoder *encoder, const char *id);
/**
 * Sets the title. Defaults to the input file's name.
 *
 * @param encoder  Encoder handle.
 * @param title    Title.
 */
VGS_ENCODER_API void vgs_encoder_set_title(vgs_encoder *encoder, const char *title);
/**
 * Sets the author.
 *
 * @param encoder  Encoder handle.
 * @param author   Author.
 */
VGS_ENCODER_API void vgs_encoder_set_author(vgs_encoder *encoder, const char *author);
/**
 * Sets the project name.
 *
 * @param encoder  Encoder handle.
 * @param project  Project name.
 */
VGS_ENCODER_API void vgs_encoder_set_project(vgs_encoder *encoder, const char *project);
/**
 * Sets the take name.
 *
 * @param encoder  Encoder handle.
 * @param take     Take name.
 */
VGS_ENCODER_API void vgs_encoder_set_take(vgs_encoder *encoder, const char *take);
/**
 * Sets the capture studio.
 *
 * @param encoder  Encoder handle.
 * @param studio   Capture studio.
 */
VGS_ENCODER_API void vgs_encoder_set_studio(vgs_encoder *encoder, const char *studio);
/**
 * Sets the copyright notice.
 *
 * @param encoder    Encoder handle.
 * @param copyright  Copyright notice.
 */
VGS_ENCODER_API void vgs_encoder_set_copyright(vgs_encoder *encoder, const char *copyright);
/**
 * Sets the authoring software name.
 *
 * @param encoder   Encoder handle.
 * @param software  Authoring software name.
 */
VGS_ENCODER_API void vgs_encoder_set_software(vgs_encoder *encoder, const char *software);
/**
 * Sets the authoring software version.
 *
 * @param encoder           Encoder handle.
 * @param software_version  Authoring software version.
 */
VGS_ENCODER_API void vgs_encoder_set_software_version(vgs_encoder *encoder, const char *software_version);
/**
 * Adds a tag. At most 64 tags; more make the encode fail.
 *
 * @param encoder  Encoder handle.
 * @param tag      Tag to add.
 */
VGS_ENCODER_API void vgs_encoder_add_tag(vgs_encoder *encoder, const char *tag);
/**
 * Removes every tag.
 *
 * @param encoder  Encoder handle.
 */
VGS_ENCODER_API void vgs_encoder_clear_tags(vgs_encoder *encoder);

/** @} */

/** @name Optional payloads */
/** @{ */

/**
 * Adds an audio track read from a file, stored as delivered. The format is taken from the
 * extension: .mp3, .aac, .m4a, .opus or .wav.
 *
 * @param encoder  Encoder handle.
 * @param path     File path.
 * @return VGS_OK, or VGS_ERROR when the extension is not recognised or the file cannot be
 *         read.
 */
VGS_ENCODER_API int vgs_encoder_set_audio_file(vgs_encoder *encoder, const char *path);
/**
 * Adds an audio track from memory, stored as delivered. The bytes are copied.
 *
 * @param encoder  Encoder handle.
 * @param data     Audio bytes.
 * @param size     Size of @p data in bytes.
 * @param format   One of vgs_audio_format.
 */
VGS_ENCODER_API void vgs_encoder_set_audio(vgs_encoder *encoder, const uint8_t *data, size_t size, int format);
/**
 * Adds a thumbnail read from a file. The format is taken from the extension: .png, .jpg,
 * .jpeg or .webp.
 *
 * @param encoder  Encoder handle.
 * @param path     File path.
 * @return VGS_OK, or VGS_ERROR when the extension is not recognised or the file cannot be
 *         read.
 */
VGS_ENCODER_API int vgs_encoder_set_thumbnail_file(vgs_encoder *encoder, const char *path);
/**
 * Adds a thumbnail from memory. The bytes are copied.
 *
 * @param encoder  Encoder handle.
 * @param data     Image bytes.
 * @param size     Size of @p data in bytes.
 * @param format   One of vgs_image_format.
 */
VGS_ENCODER_API void vgs_encoder_set_thumbnail(vgs_encoder *encoder, const uint8_t *data, size_t size, int format);
/**
 * Adds a free-form JSON block.
 *
 * @param encoder    Encoder handle.
 * @param utf8_json  JSON text, UTF-8.
 * @return VGS_OK, or VGS_ERROR.
 */
VGS_ENCODER_API int vgs_encoder_set_metadata_json(vgs_encoder *encoder, const char *utf8_json);
/**
 * Adds a second JSON block, kept separate from the first: one belongs to whoever produced
 * the capture, the other to whoever uses it.
 *
 * @param encoder    Encoder handle.
 * @param utf8_json  JSON text, UTF-8.
 * @return VGS_OK, or VGS_ERROR.
 */
VGS_ENCODER_API int vgs_encoder_set_metadata_json2(vgs_encoder *encoder, const char *utf8_json);

/** @} */

/** @name Running */
/** @{ */

/**
 * Sets the progress callback.
 *
 * @param encoder   Encoder handle.
 * @param callback  Progress callback; NULL removes it.
 * @param user      Passed unchanged to every call of @p callback.
 */
VGS_ENCODER_API void vgs_encoder_set_progress(vgs_encoder *encoder, vgs_progress_fn callback, void *user);
/**
 * Requests that a running encode stop; it then returns VGS_CANCELLED. Safe to call from
 * another thread while an encode runs.
 *
 * @param encoder  Encoder handle.
 */
VGS_ENCODER_API void vgs_encoder_cancel(vgs_encoder *encoder);

/**
 * Encodes and writes the file. It is written to a temporary and renamed, so an
 * interrupted run cannot leave a partially written file at the destination.
 *
 * @param encoder  Encoder handle.
 * @param path     Destination path.
 * @return One of vgs_encoder_status.
 */
VGS_ENCODER_API int vgs_encoder_write(vgs_encoder *encoder, const char *path);

/**
 * Encodes into memory.
 *
 * @param encoder    Encoder handle.
 * @param[out] data  Optional; on success points at the bytes, owned by the encoder and
 *                   valid until the next call on it; NULL on failure.
 * @param[out] size  Optional; on success receives their count; 0 on failure.
 * @return One of vgs_encoder_status.
 */
VGS_ENCODER_API int vgs_encoder_encode(vgs_encoder *encoder, const uint8_t **data, size_t *size);

/** @} */

/** @name Results */
/** @{ */

/**
 * @param encoder  Encoder handle.
 * @return The derived identifier of the capture last encoded: 16 bytes, never NULL; all
 *         zero when no encode has run or the last one failed.
 */
VGS_ENCODER_API const uint8_t *vgs_encoder_uuid(const vgs_encoder *encoder);
/**
 * @param encoder  Encoder handle.
 * @return The identifier as 8-4-4-4-12 lowercase hexadecimal, NUL-terminated.
 */
VGS_ENCODER_API const char *vgs_encoder_uuid_text(const vgs_encoder *encoder);
/**
 * @param encoder  Encoder handle.
 * @return Size in bytes of the capture last encoded; 0 when the last encode failed.
 */
VGS_ENCODER_API uint64_t vgs_encoder_output_size(const vgs_encoder *encoder);
/**
 * @param encoder  Encoder handle.
 * @return Description of the most recent failure; never NULL. Empty after a successful
 *         vgs_encoder_write() or vgs_encoder_encode().
 */
VGS_ENCODER_API const char *vgs_encoder_last_error(const vgs_encoder *encoder);

/** @} */

#ifdef __cplusplus
}
#endif
#endif
