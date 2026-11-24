#pragma once

#include <toast_gpu/api.hpp>

#include "asset_metadata.hpp"

namespace tste
{
	constexpr uint32 c_ddcVersion{1u};

	#define TSTE_UINT32_STR(__char0, __char1, __char2, __char3) (((__char0) << sizeof(char) * 3u) | ((__char1) << sizeof(char) * 2u) | ((__char2) << sizeof(char)) | (__char3))

	enum class EToastedAssetMagic : uint32
	{
		// TTEX
		eTexture = TSTE_UINT32_STR('T', 'T', 'E', 'X'),
		// TSMH
		eStaticMesh = TSTE_UINT32_STR('T', 'S', 'M', 'H'),
		// TPRB
		ePrefab = TSTE_UINT32_STR('T', 'P', 'R', 'B'),
	};

	#pragma pack(push, 1)

	struct ToastedAssetBaseHeader
	{
		uint32 magic{0u};
		uint32 version{c_ddcVersion};
		uint64 assetId{c_invalidAssetId};
		uint64 payloadSize{0ull}; // Total bytes after this header
	};

	static_assert(sizeof(ToastedAssetBaseHeader) == 24u);

	struct ToastedTextureHeader
	{
		math::UInt2  extent{0u, 0u};
		uint32       mipLevels{1u};
		gpu::EFormat format{gpu::EFormat::eUndefined};
		uint64       pixelDataSize{0ull}; // Size of the actual pixel data
	};

	static_assert(sizeof(ToastedTextureHeader) == 21u);

	#pragma pack(pop)

	auto ddc_hash_metadata(const AssetMetadata &p_metadata) -> uint64;

	auto ddc_resolve_path(const std::filesystem::path &p_cache_dir, uint64 p_hash) -> std::filesystem::path;

	auto ddc_write_atomic(const std::filesystem::path &p_dst_path, std::span<const std::span<const uint8>> p_data) -> bool;

	// Deletes all cache from "/.ddc".
	// May free unused space, but next time the editor starts up, all resources will have to be loaded from source, so it will take a long time...
	auto ddc_invalidate_all(const std::filesystem::path &p_cache_dir) -> bool;

	struct DecodedTexturePayload;

	auto texture_binary_serialise(const std::filesystem::path &p_dst_path, AssetID p_id, const DecodedTexturePayload &p_payload) -> bool;
	auto texture_binary_deserialise(const std::filesystem::path &p_src_path, DecodedTexturePayload &p_out_payload) -> bool;
}
