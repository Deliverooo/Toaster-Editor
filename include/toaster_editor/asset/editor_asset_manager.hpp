#pragma once

#include <filesystem>

#include <toast_gpu/api.hpp>

#include <toast_lib/map.hpp>
#include <toast_lib/set.hpp>
#include <toast_lib/pool.hpp>

#include <toast_render/mesh.hpp>

#include "asset_registry.hpp"

namespace tste
{
	struct CompletedDiskJob
	{
		AssetID    assetId{c_invalidAssetId};
		void *     payload{nullptr};
		EAssetType type{EAssetType::eMax};
		bool       success{false};
	};

	struct DecodedTexturePayload
	{
		Vector<uint8> pixelData;
		math::UInt2   extent{0u, 0u};
		uint32        mipLevels{1u};
		gpu::EFormat  format{gpu::EFormat::eUndefined};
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

	struct PendingDestroy
	{
		uint64     frame{0ull};
		uint64     handle{0ull};
		EAssetType type{EAssetType::eMax};
	};

	struct EditorAssetManagerDesc
	{
		rnd::MaterialManager *            materialMngr{nullptr};
		rnd::MeshManager *                meshMngr{nullptr};
		gpu::GPUContext *                 gpuCtx{nullptr};
		gpu::AllocationContext *          allocCtx{nullptr};
		gpu::UploadContext *              uploadCtx{nullptr};
		gpu::FrameContext *               frameCtx{nullptr};
		gpu::ResourceDescriptorHeapHandle resourceHeap{nullptr};
		std::filesystem::path             cacheDirectory;
	};

	struct EditorAssetManager
	{
		EditorAssetManagerDesc desc;

		AssetRegistry registry;

		FixedPool<TextureAsset>    textureAssets;
		FixedPool<MaterialAsset>   materialAssets;
		FixedPool<StaticMeshAsset> staticMeshAssets;
		FixedPool<PrefabAsset>     prefabAssets;

		UnorderedMap<AssetID, TextureAssetHandle>    loadedTextures;
		UnorderedMap<AssetID, MaterialAssetHandle>   loadedMaterials;
		UnorderedMap<AssetID, StaticMeshAssetHandle> loadedStaticMeshes;
		UnorderedMap<AssetID, PrefabAssetHandle>     loadedPrefabs;

		Vector<PendingDestroy> pendingDestroys;
		uint64                 frameCounter{0ull};

		mtx_t                    jobQueueMtx;
		Vector<CompletedDiskJob> completedJobs;

		mtx_t                 toastMtx;
		cnd_t                 toastCnd;
		UnorderedSet<AssetID> activeToastings;

		DecodedTexturePayload errorTexturePayload;
	};

	auto asset_mngr_create(EditorAssetManager &p_out_mngr, const EditorAssetManagerDesc &p_desc, const std::filesystem::path &p_root_dir) -> void;
	auto asset_mngr_destroy(EditorAssetManager &p_mngr) -> void;
	auto asset_mngr_update(EditorAssetManager &p_mngr) -> void;

	#pragma region texture asset

	auto texture_asset_acquire(EditorAssetManager &p_mngr, TextureAssetHandle p_handle) -> void;
	auto texture_asset_release(EditorAssetManager &p_mngr, TextureAssetHandle p_handle) -> void;

	auto texture_asset_load(EditorAssetManager &p_mngr, AssetID p_id) -> TextureAssetHandle;
	auto texture_asset_reimport(EditorAssetManager &p_mngr, AssetID p_id) -> bool;

	#pragma endregion

	#pragma region material asset

	auto material_asset_acquire(EditorAssetManager &p_mngr, MaterialAssetHandle p_handle) -> void;
	auto material_asset_release(EditorAssetManager &p_mngr, MaterialAssetHandle p_handle) -> void;

	auto material_asset_load(EditorAssetManager &p_mngr, AssetID p_id) -> MaterialAssetHandle;
	auto material_asset_set_texture(EditorAssetManager &p_mngr, MaterialAssetHandle p_material, TextureAssetHandle p_texture, rnd::EMaterialTextureType p_type) -> void;

	auto material_asset_create_new(EditorAssetManager &p_mngr, const std::filesystem::path &p_relative_dir, StringView p_name) -> AssetID;
	auto material_asset_save(EditorAssetManager &p_mngr, MaterialAssetHandle p_material) -> bool;

	#pragma endregion

	#pragma region static mesh asset

	auto static_mesh_asset_acquire(EditorAssetManager &p_mngr, StaticMeshAssetHandle p_handle) -> void;
	auto static_mesh_asset_release(EditorAssetManager &p_mngr, StaticMeshAssetHandle p_handle) -> void;

	auto static_mesh_asset_get(EditorAssetManager &p_mngr, StaticMeshAssetHandle p_handle) -> StaticMeshAsset *;
	auto static_mesh_asset_get(const EditorAssetManager &p_mngr, StaticMeshAssetHandle p_handle) -> const StaticMeshAsset *;

	auto static_mesh_asset_get_state(EditorAssetManager &p_mngr, StaticMeshAssetHandle p_handle) -> EAssetState;
	auto static_mesh_asset_get_rnd_mesh(EditorAssetManager &p_mngr, StaticMeshAssetHandle p_handle) -> rnd::StaticMeshHandle;

	auto static_mesh_asset_load(EditorAssetManager &p_mngr, AssetID p_id) -> StaticMeshAssetHandle;

	#pragma endregion

	#pragma region prefab asset

	auto prefab_asset_acquire(EditorAssetManager &p_mngr, PrefabAssetHandle p_handle) -> void;
	auto prefab_asset_release(EditorAssetManager &p_mngr, PrefabAssetHandle p_handle) -> void;

	auto prefab_asset_load(EditorAssetManager &p_mngr, AssetID p_id) -> PrefabAssetHandle;

	auto prefab_asset_get_sub_assets(EditorAssetManager &p_mngr, AssetID p_id) -> const Vector<SubAssetEntry> *;

	#pragma endregion
}
