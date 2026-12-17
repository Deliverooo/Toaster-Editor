#pragma once

#include <toast_gpu/api.hpp>

#include "asset_metadata.hpp"

struct ktxTexture2;

namespace tste
{
	constexpr uint32 c_ddcVersion{1u};

	#define TSTE_UINT32_STR(__char0, __char1, __char2, __char3) (((__char0) << sizeof(char) * 3u) | ((__char1) << sizeof(char) * 2u) | ((__char2) << sizeof(char)) | (__char3))

	enum class EToastedAssetMagic : uint32
	{
		// TTEX
		eTexture = TSTE_UINT32_STR('T', 'T', 'E', 'X'),
		// TMAT
		eMaterial = TSTE_UINT32_STR('T', 'M', 'A', 'T'),
		// TSMH
		eStaticMesh = TSTE_UINT32_STR('T', 'S', 'M', 'H'),
		// TPRB
		ePrefab = TSTE_UINT32_STR('T', 'P', 'R', 'B'),
		// TENV
		eEnvironment = TSTE_UINT32_STR('T', 'E', 'N', 'V')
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
		uint64 ktxPayloadSize{0ull}; // All of the texture data (extent, format ...) is included in here in the KTX 2.0 format
	};

	static_assert(sizeof(ToastedTextureHeader) == 8u);

	struct ToastedMaterialHeader
	{
		rnd::PerMaterialTextureArray<AssetID> textureIds;
		math::Float4                          albedoColour{1.0f, 1.0f, 1.0f, 1.0f};
		float32                               roughness{0.0f};
		float32                               metalness{0.0f};
		rnd::EMaterialFlags                   flags{0u}; // Only used for eBackfaceCulling and eTransparent
	};

	static_assert(sizeof(ToastedMaterialHeader) == 57u);

	struct ToastedStaticMeshHeader
	{
		math::Float4 boundingSphere{0.0f, 0.0f, 0.0f, 1.0f};
		uint32       vertexCount{0u};
		uint32       meshletCount{0u};
		uint32       meshletVertexCount{0u};
		uint32       meshletTriangleCount{0u};
		uint32       materialCount{0u};
	};

	static_assert(sizeof(ToastedStaticMeshHeader) == 36u);

	struct ToastedPrefabHeader
	{
		uint32 nodeCount{0u};
	};

	static_assert(sizeof(ToastedPrefabHeader) == 4u);

	struct ToastedPrefabNode
	{
		uint32                     parentIndex{UINT32_MAX};
		uint32                     nameLength{0u};
		uint32                     materialOverrideCount{0u};
		EPrefabNodeFlags::MaskType flags{0u};

		math::Float3 translation{0.0f, 0.0f, 0.0f};
		math::Float4 orientation{0.0f, 0.0f, 0.0f, 1.0f};
		math::Float3 scale{1.0f, 1.0f, 1.0f};

		AssetID meshId{c_invalidAssetId};

		math::Float3 pointLightColour{1.0f, 1.0f, 1.0f};
		float32      pointLightIntensity{1.0f};
	};

	static_assert(sizeof(ToastedPrefabNode) == 77u);

	struct ToastedEnvironmentHeader
	{
		uint64 skyboxPayloadSize{0ull};
		uint64 diffuseIrradiancePayloadSize{0ull};
	};

	static_assert(sizeof(ToastedEnvironmentHeader) == 16u);

	#pragma pack(pop)

	#pragma region payloads

	struct DecodedTexturePayload
	{
		// Only populated after the data is obtained through the ddc or by decoding on the worker thread
		ktxTexture2 *ktxTexture{nullptr};
	};

	struct DecodedMaterialPayload
	{
		MaterialAssetData assetData{};
	};

	struct DecodedStaticMeshPayload
	{
		Vector<rnd::MeshVertex> vertices;
		Vector<rnd::Meshlet>    meshlets;
		Vector<uint32>          meshletVertices;
		Vector<uint8>           meshletTriangles;
		Vector<AssetID>         materialIds;
		math::Float4            boundingSphere{0.0f, 0.0f, 0.0f, 1.0f};
	};

	struct DecodedPrefabPayload
	{
		Vector<PrefabNode> nodes;
	};

	struct DecodedEnvironmentPayload
	{
		// Only populated after the data is obtained through the ddc or by decoding on the worker thread
		ktxTexture2 *skyboxKtx{nullptr};
		ktxTexture2 *diffuseIrradianceKtx{nullptr};
	};

	#pragma endregion

	auto ddc_hash_metadata(const AssetMetadata &p_metadata) -> uint64;

	auto ddc_resolve_path(const std::filesystem::path &p_cache_dir, uint64 p_hash) -> std::filesystem::path;

	auto ddc_write_atomic(const std::filesystem::path &p_dst_path, std::span<const std::span<const uint8>> p_data) -> bool;

	// Deletes all cache from "/.ddc".
	// May free unused space, but next time the editor starts up, all resources will have to be loaded from source, so it will take a long time...
	auto ddc_invalidate_all(const std::filesystem::path &p_cache_dir) -> bool;

	// Requires the p_payload to have an valid ktxTexture2 that has already been populated with data
	auto texture_binary_serialise(const std::filesystem::path &p_dst_path, AssetID p_id, const DecodedTexturePayload &p_payload) -> bool;
	// Actually creates the ktxTexture2 in p_out_payload from the binary data
	auto texture_binary_deserialise(const std::filesystem::path &p_src_path, DecodedTexturePayload &p_out_payload) -> bool;

	auto material_binary_serialise(const std::filesystem::path &p_dst_path, AssetID p_id, const DecodedMaterialPayload &p_payload) -> bool;
	auto material_binary_deserialise(const std::filesystem::path &p_src_path, DecodedMaterialPayload &p_out_payload) -> bool;

	auto static_mesh_binary_serialise(const std::filesystem::path &p_dst_path, AssetID p_id, const DecodedStaticMeshPayload &p_payload) -> bool;
	auto static_mesh_binary_deserialise(const std::filesystem::path &p_src_path, DecodedStaticMeshPayload &p_out_payload) -> bool;

	auto prefab_binary_serialise(const std::filesystem::path &p_dst_path, AssetID p_id, const DecodedPrefabPayload &p_payload) -> bool;
	auto prefab_binary_deserialise(const std::filesystem::path &p_src_path, DecodedPrefabPayload &p_out_payload) -> bool;

	// Requires the p_payload to have valid ktxTexture2s that have already been populated with data
	auto environment_binary_serialise(const std::filesystem::path &p_dst_path, AssetID p_id, const DecodedEnvironmentPayload &p_payload) -> bool;
	// Actually creates the ktxTexture2s in p_out_payload from the binary data
	auto environment_binary_deserialise(const std::filesystem::path &p_src_path, DecodedEnvironmentPayload &p_out_payload) -> bool;
}
