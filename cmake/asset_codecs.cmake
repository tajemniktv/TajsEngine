# Pinned asset processing targets. Upstream copies and hashes: thirdparty/asset-codecs.lock.json.
set(tajs_codec_root "${CMAKE_CURRENT_LIST_DIR}/../thirdparty")
add_library(tajs_meshoptimizer STATIC
    "${tajs_codec_root}/meshoptimizer/src/clusterizer.cpp"
    "${tajs_codec_root}/meshoptimizer/src/indexcodec.cpp"
    "${tajs_codec_root}/meshoptimizer/src/simplifier.cpp"
    "${tajs_codec_root}/meshoptimizer/src/vcacheoptimizer.cpp"
    "${tajs_codec_root}/meshoptimizer/src/vfetchoptimizer.cpp"
    "${tajs_codec_root}/meshoptimizer/src/vertexcodec.cpp"
    "${tajs_codec_root}/meshoptimizer/src/vertexfilter.cpp")
target_include_directories(tajs_meshoptimizer SYSTEM PUBLIC "${tajs_codec_root}/meshoptimizer/src")
add_library(tajs_draco_decoder STATIC
    "${tajs_codec_root}/draco/src/draco/attributes/attribute_octahedron_transform.cc"
    "${tajs_codec_root}/draco/src/draco/attributes/attribute_quantization_transform.cc"
    "${tajs_codec_root}/draco/src/draco/attributes/attribute_transform.cc"
    "${tajs_codec_root}/draco/src/draco/attributes/geometry_attribute.cc"
    "${tajs_codec_root}/draco/src/draco/attributes/point_attribute.cc"
    "${tajs_codec_root}/draco/src/draco/compression/attributes/attributes_decoder.cc"
    "${tajs_codec_root}/draco/src/draco/compression/attributes/kd_tree_attributes_decoder.cc"
    "${tajs_codec_root}/draco/src/draco/compression/attributes/sequential_attribute_decoder.cc"
    "${tajs_codec_root}/draco/src/draco/compression/attributes/sequential_attribute_decoders_controller.cc"
    "${tajs_codec_root}/draco/src/draco/compression/attributes/sequential_integer_attribute_decoder.cc"
    "${tajs_codec_root}/draco/src/draco/compression/attributes/sequential_normal_attribute_decoder.cc"
    "${tajs_codec_root}/draco/src/draco/compression/attributes/sequential_quantization_attribute_decoder.cc"
    "${tajs_codec_root}/draco/src/draco/compression/bit_coders/adaptive_rans_bit_decoder.cc"
    "${tajs_codec_root}/draco/src/draco/compression/bit_coders/adaptive_rans_bit_encoder.cc"
    "${tajs_codec_root}/draco/src/draco/compression/bit_coders/direct_bit_decoder.cc"
    "${tajs_codec_root}/draco/src/draco/compression/bit_coders/direct_bit_encoder.cc"
    "${tajs_codec_root}/draco/src/draco/compression/bit_coders/rans_bit_decoder.cc"
    "${tajs_codec_root}/draco/src/draco/compression/bit_coders/rans_bit_encoder.cc"
    "${tajs_codec_root}/draco/src/draco/compression/bit_coders/symbol_bit_decoder.cc"
    "${tajs_codec_root}/draco/src/draco/compression/bit_coders/symbol_bit_encoder.cc"
    "${tajs_codec_root}/draco/src/draco/compression/decode.cc"
    "${tajs_codec_root}/draco/src/draco/compression/draco_compression_options.cc"
    "${tajs_codec_root}/draco/src/draco/compression/entropy/shannon_entropy.cc"
    "${tajs_codec_root}/draco/src/draco/compression/entropy/symbol_decoding.cc"
    "${tajs_codec_root}/draco/src/draco/compression/entropy/symbol_encoding.cc"
    "${tajs_codec_root}/draco/src/draco/compression/mesh/mesh_decoder.cc"
    "${tajs_codec_root}/draco/src/draco/compression/mesh/mesh_edgebreaker_decoder.cc"
    "${tajs_codec_root}/draco/src/draco/compression/mesh/mesh_edgebreaker_decoder_impl.cc"
    "${tajs_codec_root}/draco/src/draco/compression/mesh/mesh_sequential_decoder.cc"
    "${tajs_codec_root}/draco/src/draco/compression/point_cloud/algorithms/dynamic_integer_points_kd_tree_decoder.cc"
    "${tajs_codec_root}/draco/src/draco/compression/point_cloud/algorithms/float_points_tree_decoder.cc"
    "${tajs_codec_root}/draco/src/draco/compression/point_cloud/point_cloud_decoder.cc"
    "${tajs_codec_root}/draco/src/draco/compression/point_cloud/point_cloud_kd_tree_decoder.cc"
    "${tajs_codec_root}/draco/src/draco/compression/point_cloud/point_cloud_sequential_decoder.cc"
    "${tajs_codec_root}/draco/src/draco/core/bit_utils.cc"
    "${tajs_codec_root}/draco/src/draco/core/cycle_timer.cc"
    "${tajs_codec_root}/draco/src/draco/core/data_buffer.cc"
    "${tajs_codec_root}/draco/src/draco/core/decoder_buffer.cc"
    "${tajs_codec_root}/draco/src/draco/core/divide.cc"
    "${tajs_codec_root}/draco/src/draco/core/draco_types.cc"
    "${tajs_codec_root}/draco/src/draco/core/encoder_buffer.cc"
    "${tajs_codec_root}/draco/src/draco/core/hash_utils.cc"
    "${tajs_codec_root}/draco/src/draco/core/options.cc"
    "${tajs_codec_root}/draco/src/draco/core/quantization_utils.cc"
    "${tajs_codec_root}/draco/src/draco/mesh/mesh.cc"
    "${tajs_codec_root}/draco/src/draco/mesh/corner_table.cc"
    "${tajs_codec_root}/draco/src/draco/mesh/mesh_attribute_corner_table.cc"
    "${tajs_codec_root}/draco/src/draco/mesh/mesh_splitter.cc"
    "${tajs_codec_root}/draco/src/draco/mesh/mesh_utils.cc"
    "${tajs_codec_root}/draco/src/draco/metadata/geometry_metadata.cc"
    "${tajs_codec_root}/draco/src/draco/metadata/json_entity.cc"
    "${tajs_codec_root}/draco/src/draco/metadata/metadata.cc"
    "${tajs_codec_root}/draco/src/draco/metadata/metadata_decoder.cc"
    "${tajs_codec_root}/draco/src/draco/metadata/property_attribute.cc"
    "${tajs_codec_root}/draco/src/draco/metadata/property_table.cc"
    "${tajs_codec_root}/draco/src/draco/metadata/property_texture.cc"
    "${tajs_codec_root}/draco/src/draco/metadata/structural_metadata.cc"
    "${tajs_codec_root}/draco/src/draco/metadata/structural_metadata_schema.cc"
    "${tajs_codec_root}/draco/src/draco/point_cloud/point_cloud.cc"
    "${tajs_codec_root}/draco/src/draco/point_cloud/point_cloud_builder.cc")
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated/draco")
configure_file("${CMAKE_CURRENT_LIST_DIR}/draco_features.h.in" "${CMAKE_CURRENT_BINARY_DIR}/generated/draco/draco_features.h" COPYONLY)
target_include_directories(tajs_draco_decoder SYSTEM PUBLIC "${tajs_codec_root}/draco/src" "${CMAKE_CURRENT_BINARY_DIR}/generated")
add_library(tajs_basis_decoder STATIC "${tajs_codec_root}/basis_universal/transcoder/basisu_transcoder.cpp"
    "${tajs_codec_root}/basis_universal/zstd/zstddeclib.c")
target_compile_features(tajs_basis_decoder PRIVATE cxx_std_17)
target_include_directories(tajs_basis_decoder SYSTEM PUBLIC "${tajs_codec_root}/basis_universal/transcoder")
target_compile_definitions(tajs_basis_decoder PRIVATE BASISD_SUPPORT_KTX2=1 BASISD_SUPPORT_KTX2_ZSTD=1)
add_library(tajs_webp_decoder STATIC
    "${tajs_codec_root}/libwebp/src/dec/alpha_dec.c"
    "${tajs_codec_root}/libwebp/src/dec/buffer_dec.c"
    "${tajs_codec_root}/libwebp/src/dec/frame_dec.c"
    "${tajs_codec_root}/libwebp/src/dec/idec_dec.c"
    "${tajs_codec_root}/libwebp/src/dec/io_dec.c"
    "${tajs_codec_root}/libwebp/src/dec/quant_dec.c"
    "${tajs_codec_root}/libwebp/src/dec/tree_dec.c"
    "${tajs_codec_root}/libwebp/src/dec/vp8_dec.c"
    "${tajs_codec_root}/libwebp/src/dec/vp8l_dec.c"
    "${tajs_codec_root}/libwebp/src/dec/webp_dec.c"
    "${tajs_codec_root}/libwebp/src/dsp/alpha_processing.c"
    "${tajs_codec_root}/libwebp/src/dsp/alpha_processing_mips_dsp_r2.c"
    "${tajs_codec_root}/libwebp/src/dsp/alpha_processing_neon.c"
    "${tajs_codec_root}/libwebp/src/dsp/alpha_processing_sse2.c"
    "${tajs_codec_root}/libwebp/src/dsp/alpha_processing_sse41.c"
    "${tajs_codec_root}/libwebp/src/dsp/cpu.c"
    "${tajs_codec_root}/libwebp/src/dsp/dec.c"
    "${tajs_codec_root}/libwebp/src/dsp/dec_clip_tables.c"
    "${tajs_codec_root}/libwebp/src/dsp/dec_mips32.c"
    "${tajs_codec_root}/libwebp/src/dsp/dec_mips_dsp_r2.c"
    "${tajs_codec_root}/libwebp/src/dsp/dec_msa.c"
    "${tajs_codec_root}/libwebp/src/dsp/dec_neon.c"
    "${tajs_codec_root}/libwebp/src/dsp/dec_sse2.c"
    "${tajs_codec_root}/libwebp/src/dsp/dec_sse41.c"
    "${tajs_codec_root}/libwebp/src/dsp/filters.c"
    "${tajs_codec_root}/libwebp/src/dsp/filters_mips_dsp_r2.c"
    "${tajs_codec_root}/libwebp/src/dsp/filters_msa.c"
    "${tajs_codec_root}/libwebp/src/dsp/filters_neon.c"
    "${tajs_codec_root}/libwebp/src/dsp/filters_sse2.c"
    "${tajs_codec_root}/libwebp/src/dsp/lossless.c"
    "${tajs_codec_root}/libwebp/src/dsp/lossless_avx2.c"
    "${tajs_codec_root}/libwebp/src/dsp/lossless_mips_dsp_r2.c"
    "${tajs_codec_root}/libwebp/src/dsp/lossless_msa.c"
    "${tajs_codec_root}/libwebp/src/dsp/lossless_neon.c"
    "${tajs_codec_root}/libwebp/src/dsp/lossless_sse2.c"
    "${tajs_codec_root}/libwebp/src/dsp/lossless_sse41.c"
    "${tajs_codec_root}/libwebp/src/dsp/rescaler.c"
    "${tajs_codec_root}/libwebp/src/dsp/rescaler_mips32.c"
    "${tajs_codec_root}/libwebp/src/dsp/rescaler_mips_dsp_r2.c"
    "${tajs_codec_root}/libwebp/src/dsp/rescaler_msa.c"
    "${tajs_codec_root}/libwebp/src/dsp/rescaler_neon.c"
    "${tajs_codec_root}/libwebp/src/dsp/rescaler_sse2.c"
    "${tajs_codec_root}/libwebp/src/dsp/upsampling.c"
    "${tajs_codec_root}/libwebp/src/dsp/upsampling_mips_dsp_r2.c"
    "${tajs_codec_root}/libwebp/src/dsp/upsampling_msa.c"
    "${tajs_codec_root}/libwebp/src/dsp/upsampling_neon.c"
    "${tajs_codec_root}/libwebp/src/dsp/upsampling_sse2.c"
    "${tajs_codec_root}/libwebp/src/dsp/upsampling_sse41.c"
    "${tajs_codec_root}/libwebp/src/dsp/yuv.c"
    "${tajs_codec_root}/libwebp/src/dsp/yuv_mips32.c"
    "${tajs_codec_root}/libwebp/src/dsp/yuv_mips_dsp_r2.c"
    "${tajs_codec_root}/libwebp/src/dsp/yuv_neon.c"
    "${tajs_codec_root}/libwebp/src/dsp/yuv_sse2.c"
    "${tajs_codec_root}/libwebp/src/dsp/yuv_sse41.c"
    "${tajs_codec_root}/libwebp/src/utils/bit_reader_utils.c"
    "${tajs_codec_root}/libwebp/src/utils/color_cache_utils.c"
    "${tajs_codec_root}/libwebp/src/utils/filters_utils.c"
    "${tajs_codec_root}/libwebp/src/utils/huffman_utils.c"
    "${tajs_codec_root}/libwebp/src/utils/palette.c"
    "${tajs_codec_root}/libwebp/src/utils/quant_levels_dec_utils.c"
    "${tajs_codec_root}/libwebp/src/utils/random_utils.c"
    "${tajs_codec_root}/libwebp/src/utils/rescaler_utils.c"
    "${tajs_codec_root}/libwebp/src/utils/thread_utils.c"
    "${tajs_codec_root}/libwebp/src/utils/utils.c")
# libwebp's MSVC-compatible headers enable SSE4.1 and AVX2 implementations
# regardless of clang-cl's baseline ISA. Match those requirements on the
# specialized translation units only; the upstream CPU dispatch remains baseline.
if(CMAKE_C_COMPILER_ID STREQUAL "Clang" AND TAJS_CPU_TARGET STREQUAL "x64")
    foreach(source IN ITEMS alpha_processing dec lossless upsampling yuv)
        set_source_files_properties("${tajs_codec_root}/libwebp/src/dsp/${source}_sse41.c"
            PROPERTIES COMPILE_OPTIONS "/clang:-msse4.1")
    endforeach()
    set_source_files_properties("${tajs_codec_root}/libwebp/src/dsp/lossless_avx2.c"
        PROPERTIES COMPILE_OPTIONS "/clang:-mavx2")
endif()
target_include_directories(tajs_webp_decoder SYSTEM PUBLIC "${tajs_codec_root}/libwebp" "${tajs_codec_root}/libwebp/src")
add_library(tajs_exr_decoder STATIC
    "${tajs_codec_root}/tinyexr/src/exr_attr.c"
    "${tajs_codec_root}/tinyexr/src/exr_b44.c"
    "${tajs_codec_root}/tinyexr/src/exr_codec.c"
    "${tajs_codec_root}/tinyexr/src/exr_color.c"
    "${tajs_codec_root}/tinyexr/src/exr_context.c"
    "${tajs_codec_root}/tinyexr/src/exr_convert.c"
    "${tajs_codec_root}/tinyexr/src/exr_core.c"
    "${tajs_codec_root}/tinyexr/src/exr_cpu.c"
    "${tajs_codec_root}/tinyexr/src/exr_deep.c"
    "${tajs_codec_root}/tinyexr/src/exr_deflate.c"
    "${tajs_codec_root}/tinyexr/src/exr_fpnge.c"
    "${tajs_codec_root}/tinyexr/src/exr_half.c"
    "${tajs_codec_root}/tinyexr/src/exr_jph.c"
    "${tajs_codec_root}/tinyexr/src/exr_jph_simd.c"
    "${tajs_codec_root}/tinyexr/src/exr_jph_simd_neon.c"
    "${tajs_codec_root}/tinyexr/src/exr_libdeflate.c"
    "${tajs_codec_root}/tinyexr/src/exr_mip.c"
    "${tajs_codec_root}/tinyexr/src/exr_piz.c"
    "${tajs_codec_root}/tinyexr/src/exr_pxr24.c"
    "${tajs_codec_root}/tinyexr/src/exr_reader.c"
    "${tajs_codec_root}/tinyexr/src/exr_resize.c"
    "${tajs_codec_root}/tinyexr/src/exr_rle.c"
    "${tajs_codec_root}/tinyexr/src/exr_simd_neon.c"
    "${tajs_codec_root}/tinyexr/src/exr_simd_x86.c"
    "${tajs_codec_root}/tinyexr/src/exr_source.c"
    "${tajs_codec_root}/tinyexr/src/exr_source_part.c"
    "${tajs_codec_root}/tinyexr/src/exr_stdio.c"
    "${tajs_codec_root}/tinyexr/src/exr_thread.c"
    "${tajs_codec_root}/tinyexr/src/exr_tonemap.c"
    "${tajs_codec_root}/tinyexr/src/exr_util_simd_neon.c"
    "${tajs_codec_root}/tinyexr/src/exr_util_simd_x86.c"
    "${tajs_codec_root}/tinyexr/src/exr_writer.c"
    "${tajs_codec_root}/tinyexr/src/exr_zip.c"
    "${CMAKE_CURRENT_LIST_DIR}/../engine/platform/exr_zstd.c")
target_include_directories(tajs_exr_decoder SYSTEM PUBLIC "${tajs_codec_root}/tinyexr/include")
target_include_directories(tajs_exr_decoder PRIVATE "${tajs_codec_root}/basis_universal/zstd")
target_link_libraries(tajs_exr_decoder PRIVATE tajs_basis_decoder)
if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
    set_property(SOURCE
        "${tajs_codec_root}/tinyexr/src/exr_jph.c"
        "${tajs_codec_root}/tinyexr/src/exr_jph_simd.c"
        APPEND PROPERTY COMPILE_OPTIONS "/FI${CMAKE_CURRENT_LIST_DIR}/tinyexr_msvc.h")
endif()
set_target_properties(tajs_exr_decoder PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)
foreach(codec IN ITEMS tajs_meshoptimizer tajs_draco_decoder tajs_basis_decoder tajs_webp_decoder tajs_exr_decoder)
    set_target_properties(${codec} PROPERTIES POSITION_INDEPENDENT_CODE ON)
    if(MSVC)
        target_compile_options(${codec} PRIVATE /W0)
    endif()
endforeach()
