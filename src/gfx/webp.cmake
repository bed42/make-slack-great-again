# libwebp's decoder and demuxer built here, from a pinned release tarball
# like FreeType and HarfBuzz (text/font_libs.cmake): every build decodes
# WebP (Slack and Mattermost emoji, GIPHY's animated WebP, attachments),
# with no system library. Only what decodes: no encoder, mux or sharpyuv;
# single-threaded (no config.h: WEBP_USE_THREAD stays off). The SIMD files
# compile to nothing where their instructions aren't there (NEON on arm64,
# SSE2 on x86-64), so one list builds everywhere.
#
# Offline builds: -DFETCHCONTENT_SOURCE_DIR_MSGA_WEBP=<unpacked libwebp-1.6.0>.
include(FetchContent)
FetchContent_Declare(msga_webp
    URL https://storage.googleapis.com/downloads.webmproject.org/releases/webp/libwebp-1.6.0.tar.gz
    URL_HASH SHA256=e4ab7009bf0629fd11982d4c2aa83964cf244cffba7347ecd39019a9e38c4564
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR no-cmake-here)
FetchContent_MakeAvailable(msga_webp)
set(_wp ${msga_webp_SOURCE_DIR}/src)

# As makefile.unix lists them: DEC_OBJS, DSP_DEC_OBJS, UTILS_DEC_OBJS and
# DEMUX_OBJS (libwebpdecoder plus libwebpdemux).
set(_webp_sources
    dec/alpha_dec dec/buffer_dec dec/frame_dec dec/idec_dec dec/io_dec dec/quant_dec
    dec/tree_dec dec/vp8_dec dec/vp8l_dec dec/webp_dec
    dsp/alpha_processing dsp/alpha_processing_mips_dsp_r2 dsp/alpha_processing_neon
    dsp/alpha_processing_sse2 dsp/alpha_processing_sse41 dsp/cpu dsp/dec dsp/dec_clip_tables
    dsp/dec_mips32 dsp/dec_mips_dsp_r2 dsp/dec_msa dsp/dec_neon dsp/dec_sse2 dsp/dec_sse41
    dsp/filters dsp/filters_mips_dsp_r2 dsp/filters_msa dsp/filters_neon dsp/filters_sse2
    dsp/lossless dsp/lossless_mips_dsp_r2 dsp/lossless_msa dsp/lossless_neon dsp/lossless_sse2
    dsp/lossless_sse41 dsp/rescaler dsp/rescaler_mips32 dsp/rescaler_mips_dsp_r2
    dsp/rescaler_msa dsp/rescaler_neon dsp/rescaler_sse2 dsp/upsampling
    dsp/upsampling_mips_dsp_r2 dsp/upsampling_msa dsp/upsampling_neon dsp/upsampling_sse2
    dsp/upsampling_sse41 dsp/yuv dsp/yuv_mips32 dsp/yuv_mips_dsp_r2 dsp/yuv_neon dsp/yuv_sse2
    dsp/yuv_sse41
    utils/bit_reader_utils utils/color_cache_utils utils/filters_utils utils/huffman_utils
    utils/palette utils/quant_levels_dec_utils utils/random_utils utils/rescaler_utils
    utils/thread_utils utils/utils
    demux/anim_decode demux/demux)
list(TRANSFORM _webp_sources PREPEND ${_wp}/)
list(TRANSFORM _webp_sources APPEND .c)
add_library(msga_webp STATIC ${_webp_sources})
# <webp/decode.h> for msga; the sources' own "src/dsp/dsp.h" from the root.
target_include_directories(msga_webp SYSTEM PUBLIC ${_wp})
target_include_directories(msga_webp PRIVATE ${msga_webp_SOURCE_DIR})
# Third-party code: its own flags, no warnings, size-optimised, no unwind
# tables (nothing unwinds through it).
target_compile_options(msga_webp PRIVATE ${MSGA_SIZE_OPT} -w -ffunction-sections
    -fdata-sections -fvisibility=hidden -fno-asynchronous-unwind-tables -fno-unwind-tables)
