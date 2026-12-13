# Core Image Handling target ownership.
# 2. Core Image Handling 
# ==============================================================================

# ImageBuffer (Platform specific deps handling)
set(IMAGE_BUFFER_SRCS ${ALCEDO_SRC_ROOT}/image/image_buffer.cpp)
add_library(ImageBuffer ${IMAGE_BUFFER_SRCS})
target_include_directories(ImageBuffer PUBLIC "${ALCEDO_INCLUDE_ROOT}")

# Common dependencies
# AlcedoLog is public here because ImageBuffer is the base of every core library: the templates in
# the edit runtime and gpu headers (renderer, arenas, texture pool) log from any target that
# includes them.
set(IMAGE_BUFFER_DEPS ${ALCEDO_OPENCV_CORE_DEPS} libraw::raw_r TimeProvider JSON StrConv
    AlcedoLog)

# Platform specific dependencies
if (WIN32)
    target_link_libraries(ImageBuffer PUBLIC ${IMAGE_BUFFER_DEPS} xxHash::xxhash)
else()
    target_link_libraries(ImageBuffer PUBLIC ${IMAGE_BUFFER_DEPS} xxHash)
endif()

# Raster source color description values: transfer evaluation, usability check and JSON. No
# file parsing, so the pipeline document can link it.
def_library(RasterColorModel
    SOURCES ${ALCEDO_SRC_ROOT}/image/raster_color_model.cpp
    PUBLIC_DEPS JSON ColorEncodingCatalog
)

# EXIF and XMP of image files: TIFF, RAW containers, JPEG, PNG, RAF and CR3.
def_library(ImageFileMetadata
    SOURCES
        ${ALCEDO_INCLUDE_ROOT}/image/file_metadata.hpp
        ${ALCEDO_SRC_ROOT}/image/file_metadata/exif_data.cpp
        ${ALCEDO_SRC_ROOT}/image/file_metadata/file_metadata_reader.cpp
        ${ALCEDO_SRC_ROOT}/image/file_metadata/xmp_packet_parser.cpp
)
# See the zlib note of Image below.
target_link_libraries(ImageFileMetadata PRIVATE
    $<IF:$<TARGET_EXISTS:zlibstatic>,zlibstatic,ZLIB::ZLIB>)

# Image Base
def_library(Image
    SOURCES ${ALCEDO_SRC_ROOT}/image/image.cpp 
    ${ALCEDO_SRC_ROOT}/image/metadata_extractor.cpp
    ${ALCEDO_SRC_ROOT}/image/metadata/camera_color_matrix_db.cpp
    ${ALCEDO_SRC_ROOT}/image/metadata/camera_name_match.cpp
    ${ALCEDO_SRC_ROOT}/image/metadata/dng_color_metadata.cpp
    ${ALCEDO_SRC_ROOT}/image/metadata/dng_import_fast_path.cpp
    ${ALCEDO_SRC_ROOT}/image/metadata/exif_display_mapper.cpp
    ${ALCEDO_SRC_ROOT}/image/metadata/hdr_marker_probe.cpp
    ${ALCEDO_SRC_ROOT}/image/metadata/lens_identity_resolver.cpp
    ${ALCEDO_SRC_ROOT}/image/metadata/libraw_metadata_mapper.cpp
    ${ALCEDO_SRC_ROOT}/image/metadata/metadata_values.cpp
    ${ALCEDO_SRC_ROOT}/image/metadata/nikon_lens_id_table.cpp
    ${ALCEDO_SRC_ROOT}/image/metadata/raster_metadata_reader.cpp
    ${ALCEDO_SRC_ROOT}/image/dng_color_profile_import.cpp
    ${ALCEDO_SRC_ROOT}/image/dng_color_profile_cache.cpp
    ${ALCEDO_SRC_ROOT}/image/dcp_file_reader.cpp
    ${ALCEDO_SRC_ROOT}/image/dcp_profile_library.cpp
    ${ALCEDO_SRC_ROOT}/image/dcp_source_tables.cpp
    ${ALCEDO_SRC_ROOT}/image/dng_tone_curve.cpp
    ${ALCEDO_SRC_ROOT}/image/raster_color_description.cpp
    ${ALCEDO_SRC_ROOT}/image/raster_container_reader.cpp
    ${ALCEDO_SRC_ROOT}/image/icc_profile_reader.cpp
    ${ALCEDO_SRC_ROOT}/image/image_content_class.cpp
    PUBLIC_DEPS ImageBuffer RasterColorModel ImageFileMetadata
)
# The bundled gRPC builds a static zlib with the same symbols. When it exists, Image uses it,
# so that a target that links both gRPC and Image has one zlib.
target_link_libraries(Image PRIVATE OpenImageIO::OpenImageIO lcms2::lcms2
    $<IF:$<TARGET_EXISTS:zlibstatic>,zlibstatic,ZLIB::ZLIB> Sha256Digest)

# Image Pool
def_library(ImagePool
    SOURCES ${ALCEDO_SRC_ROOT}/storage/image_pool/image_pool_manager.cpp
    PRIVATE_DEPS Image
)

# ==============================================================================
