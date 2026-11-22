#pragma once

#include <filesystem>
#include <toast_gpu/api.hpp>
#include <toast_lib/map.hpp>
#include <toast_lib/pool.hpp>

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

	struct PendingDestroy
	{
		uint64     frame{0ull};
		uint64     handle{0ull};
		EAssetType type{EAssetType::eMax};
	};

	struct EditorAssetManagerDesc
	{
		rnd::MaterialManager *            materialMngr{nullptr};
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

		FixedPool<TextureAsset>  textureAssets;
		FixedPool<MaterialAsset> materialAssets;

		UnorderedMap<AssetID, TextureAssetHandle>  loadedTextures;
		UnorderedMap<AssetID, MaterialAssetHandle> loadedMaterials;

		Vector<PendingDestroy> pendingDestroys;
		uint64                 frameCounter{0ull};

		mtx_t                    jobQueueMtx;
		Vector<CompletedDiskJob> completedJobs;

		DecodedTexturePayload errorTexturePayload;
	};

	auto asset_mngr_create(EditorAssetManager &p_out_mngr, const EditorAssetManagerDesc &p_desc, const std::filesystem::path &p_root_dir) -> void;
	auto asset_mngr_destroy(EditorAssetManager &p_mngr) -> void;
	auto asset_mngr_update(EditorAssetManager &p_mngr) -> void;

	auto texture_asset_acquire(EditorAssetManager &p_mngr, TextureAssetHandle p_handle) -> void;
	auto texture_asset_release(EditorAssetManager &p_mngr, TextureAssetHandle p_handle) -> void;

	auto material_asset_acquire(EditorAssetManager &p_mngr, MaterialAssetHandle p_handle) -> void;
	auto material_asset_release(EditorAssetManager &p_mngr, MaterialAssetHandle p_handle) -> void;

	auto texture_asset_load(EditorAssetManager &p_mngr, AssetID p_id) -> TextureAssetHandle;
	auto texture_asset_reimport(EditorAssetManager &p_mngr, AssetID p_id) -> bool;

	auto material_asset_load(EditorAssetManager &p_mngr, AssetID p_id) -> MaterialAssetHandle;
	auto material_asset_set_texture(EditorAssetManager &p_mngr, MaterialAssetHandle p_material, TextureAssetHandle p_texture, rnd::EMaterialTextureType p_type) -> void;

	auto material_asset_create_new(EditorAssetManager &p_mngr, const std::filesystem::path &p_relative_dir, StringView p_name) -> AssetID;
	auto material_asset_save(EditorAssetManager &p_mngr, MaterialAssetHandle p_material) -> bool;
}
