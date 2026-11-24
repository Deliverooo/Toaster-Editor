#include "toaster_editor/asset/editor_asset_manager.hpp"
#include "toaster_editor/asset/ddc.hpp"

#include <execution>
#include <print>
#include <fstream>
#include <toast_gpu/api.hpp>
#include <toast_gpu/frame.hpp>
#include <toast_gpu/upload.hpp>

#include <stb/stb_image.h>

#include <simdjson.h>

namespace tste
{
	static auto _parse_hex_asset_id(StringView p_str, AssetID &p_out_id) -> bool
	{
		if (p_str.size() != 18ull || !p_str.starts_with("0x"))
			return false;

		AssetID    id{c_invalidAssetId};
		const auto [ptr, ec]{std::from_chars(p_str.data() + 2ull, p_str.data() + p_str.size(), id, 16)};
		if (ec != std::errc{})
			return false;

		p_out_id = id;
		return true;
	}

	static constexpr CString c_defaultMaterialDataTemplate{
		"{{\n" "\t\"version\": 1,\n" "\t\"albedoColour\": [{}, {}, {}, {}],\n" "\t\"roughness\": {},\n" "\t\"metalness\": {},\n" "\t\"backfaceCulling\": {},\n"
		"\t\"transparent\": {},\n" "\t\"textures\": {{\n" "\t\t\"albedoMap\": \"0x{:016x}\",\n" "\t\t\"normalMap\": \"0x{:016x}\",\n"
		"\t\t\"roughnessMap\": \"0x{:016x}\",\n" "\t\t\"metalnessMap\": \"0x{:016x}\"\n" "\t}}\n" "}}\n",
	};

	auto _decode_texture_from_disk(const std::filesystem::path &p_path, const TextureImportSettings &p_import_settings, DecodedTexturePayload *p_payload) -> bool
	{
		int32 width{0};
		int32 height{0};
		int32 num_channels{0};

		uint8 *data{stbi_load(p_path.string().c_str(), &width, &height, &num_channels, 4)};
		if (!data)
			return false;

		const uint64 buffer_size{width * height * sizeof(uint32)};
		p_payload->pixelData.resize(buffer_size);
		std::memcpy(p_payload->pixelData.data(), data, buffer_size);

		p_payload->format    = p_import_settings.srgb ? gpu::EFormat::eR8G8B8A8Srgb : gpu::EFormat::eR8G8B8A8Unorm;
		p_payload->extent    = {static_cast<uint32>(width), static_cast<uint32>(height)};
		p_payload->mipLevels = p_import_settings.generateMips ? static_cast<uint32>(std::floor(std::log2(std::max(width, height)))) + 1u : 1u;

		stbi_image_free(data);

		return true;
	}

	auto _material_asset_data_serialise(const std::filesystem::path &p_dst_path, const MaterialAssetData &p_data) -> bool
	{
		std::ofstream out_file{p_dst_path, std::ios::out | std::ios::trunc};
		if (!out_file.is_open())
			return false;

		std::print(out_file, c_defaultMaterialDataTemplate, p_data.albedoColour.x, p_data.albedoColour.y, p_data.albedoColour.z, p_data.albedoColour.w, p_data.roughness,
				   p_data.metalness, p_data.backfaceCulling, p_data.transparent, p_data.textureIds[rnd::EMaterialTextureType::eAlbedoMap],
				   p_data.textureIds[rnd::EMaterialTextureType::eNormalMap], p_data.textureIds[rnd::EMaterialTextureType::eRoughnessMap],
				   p_data.textureIds[rnd::EMaterialTextureType::eMetalnessMap]);

		return out_file.good();
	}

	// Parses the .tmat file
	auto _decode_material_from_disk(const std::filesystem::path &p_path, DecodedMaterialPayload *p_payload) -> bool
	{
		simdjson::padded_string json;
		if (simdjson::padded_string::load(p_path.string()).get(json) != simdjson::SUCCESS)
			return false;

		thread_local simdjson::ondemand::parser parser;
		simdjson::ondemand::document            doc;
		if (parser.iterate(json).get(doc) != simdjson::SUCCESS)
			return false;

		uint64 version{0ull};
		if (doc["version"].get_uint64().get(version) != simdjson::SUCCESS || version != 1ull)
			return false;

		simdjson::ondemand::array colour_arr;
		if (doc["albedoColour"].get_array().get(colour_arr) == simdjson::SUCCESS)
		{
			uint32             index{0u};
			Array<float32, 4u> colour{1.0f, 1.0f, 1.0f, 1.0f};
			for (auto elem: colour_arr)
			{
				float64 value{1.0};
				if (index < 4u && elem.get_double().get(value) == simdjson::SUCCESS)
					colour[index++] = static_cast<float32>(value);

				p_payload->assetData.albedoColour = math::Float4{colour.data()};
			}
		}

		float64 scalar{0.0};
		if (doc["roughness"].get_double().get(scalar) == simdjson::SUCCESS)
			p_payload->assetData.roughness = static_cast<float32>(scalar);
		if (doc["metalness"].get_double().get(scalar) == simdjson::SUCCESS)
			p_payload->assetData.metalness = static_cast<float32>(scalar);

		bool flag{false};
		if (doc["backfaceCulling"].get_bool().get(flag) == simdjson::SUCCESS)
			p_payload->assetData.backfaceCulling = flag;
		if (doc["transparent"].get_bool().get(flag) == simdjson::SUCCESS)
			p_payload->assetData.transparent = flag;

		simdjson::ondemand::object textures_obj;
		if (doc["textures"].get_object().get(textures_obj) == simdjson::SUCCESS)
		{
			StringView id_str;
			if (textures_obj["albedoMap"].get_string().get(id_str) == simdjson::SUCCESS)
				_parse_hex_asset_id(id_str, p_payload->assetData.textureIds[rnd::EMaterialTextureType::eAlbedoMap]);
			if (textures_obj["normalMap"].get_string().get(id_str) == simdjson::SUCCESS)
				_parse_hex_asset_id(id_str, p_payload->assetData.textureIds[rnd::EMaterialTextureType::eNormalMap]);
			if (textures_obj["roughnessMap"].get_string().get(id_str) == simdjson::SUCCESS)
				_parse_hex_asset_id(id_str, p_payload->assetData.textureIds[rnd::EMaterialTextureType::eRoughnessMap]);
			if (textures_obj["metalnessMap"].get_string().get(id_str) == simdjson::SUCCESS)
				_parse_hex_asset_id(id_str, p_payload->assetData.textureIds[rnd::EMaterialTextureType::eMetalnessMap]);
		}

		return true;
	}

	auto _dispatch_texture_load_job(EditorAssetManager &         p_mngr, AssetID p_id, const TextureImportSettings &p_import_settings,
									const std::filesystem::path &p_cache_path) -> void
	{
		std::thread{
			[&p_mngr, texture_path = asset_registry_resolve(p_mngr.registry, p_id), p_id, p_import_settings, p_cache_path]()
			{
				auto payload{new DecodedTexturePayload{}};
				bool success{false};

				std::error_code error_code{};
				if (!p_cache_path.empty() && std::filesystem::exists(p_cache_path, error_code))
					success = texture_binary_deserialise(p_cache_path, *payload);

				if (!success)
				{
					success = _decode_texture_from_disk(texture_path, p_import_settings, payload);
					if (success && !p_cache_path.empty())
						texture_binary_serialise(p_cache_path, p_id, *payload);
				}

				std::println("Success: {}", success);

				if (!success)
				{
					delete payload;
					payload = nullptr;
				}

				mtx_lock(&p_mngr.jobQueueMtx);
				p_mngr.completedJobs.emplace_back(CompletedDiskJob{.assetId = p_id, .payload = payload, .type = EAssetType::eTexture, .success = success});
				mtx_unlock(&p_mngr.jobQueueMtx);
			}
		}.detach();
	}

	auto _process_completed_texture_job(EditorAssetManager &p_mngr, const CompletedDiskJob &p_job) -> void
	{
		auto it{p_mngr.loadedTextures.find(p_job.assetId)};
		if (it == p_mngr.loadedTextures.end())
			return;

		auto asset{p_mngr.textureAssets.try_get(it->second)};
		if (!asset)
			return;

		auto payload{static_cast<DecodedTexturePayload *>(p_job.payload)};

		// If the texture failed to load, we still create it, just with a new error payload.
		if (!p_job.success || !payload)
		{
			asset->state = EAssetState::eFailed; // Technically only for the editor
			payload      = &p_mngr.errorTexturePayload;
		}

		gpu::TextureDesc texture_desc{};
		texture_desc.extent      = {payload->extent.x, payload->extent.y, 1u};
		texture_desc.mipCount    = payload->mipLevels;
		texture_desc.layerCount  = 1u;
		texture_desc.type        = gpu::ETextureType::e2D;
		texture_desc.sampleCount = gpu::ESampleCount::e1;
		texture_desc.format      = payload->format;
		texture_desc.usage       = gpu::ETextureUsageFlagBits::eSampled | gpu::ETextureUsageFlagBits::eTransferSrc | gpu::ETextureUsageFlagBits::eTransferDst;

		// Create the texture and heap slot into the pre-allocated handles
		gpu::texture_create_into(p_mngr.desc.gpuCtx, asset->texture, texture_desc);
		gpu::resource_descriptor_heap_write_texture(p_mngr.desc.gpuCtx, p_mngr.desc.resourceHeap, asset->shaderReadHeapSlot, asset->texture, false);

		constexpr gpu::BufferTextureCopyRegion copy_region{
			.bufferOffset = 0ull,
			.textureOffset = {0, 0, 0},
			.textureExtent = {0u, 0u, 0u},
			.textureSubresource = {.mipLevel = 0u, .baseLayer = 0u, .layerCount = 1u}
		};

		asset->state = EAssetState::eUploadingToGPU;
		gpu::upload_data_to_textures(p_mngr.desc.uploadCtx, asset->texture,
									 gpu::TextureUploadDesc{.data = payload->pixelData.data(), .size = payload->pixelData.size(), .uploadRegions = copy_region},
									 asset->stateTracker);
	}

	auto _process_completed_material_job(EditorAssetManager &p_mngr, const CompletedDiskJob &p_job) -> void
	{
		auto it{p_mngr.loadedMaterials.find(p_job.assetId)};
		if (it == p_mngr.loadedMaterials.end())
			return;

		auto asset{p_mngr.materialAssets.try_get(it->second)};
		if (!asset)
			return;

		auto payload{static_cast<DecodedMaterialPayload *>(p_job.payload)};
		if (!p_job.success || !payload)
		{
			asset->state = EAssetState::eFailed;
			return;
		}

		rnd::MaterialManager *material_mngr{p_mngr.desc.materialMngr};

		rnd::Material &material{rnd::material_get(p_mngr.desc.materialMngr, asset->material)};

		material.params.albedoColour = payload->assetData.albedoColour;
		material.params.roughness    = payload->assetData.roughness;
		material.params.metalness    = payload->assetData.metalness;

		material.params.flags = rnd::EMaterialFlagBits::eNoNormalMap | rnd::EMaterialFlagBits::eNoRoughnessMap | rnd::EMaterialFlagBits::eNoMetalnessMap;
		material.params.flags |= payload->assetData.backfaceCulling ? rnd::EMaterialFlagBits::eBackfaceCulling : rnd::EMaterialFlagBits{0u};
		material.params.flags |= payload->assetData.transparent ? rnd::EMaterialFlagBits::eTransparent : rnd::EMaterialFlagBits{0u};

		for (uint8 i{0u}; i < static_cast<uint8_t>(rnd::EMaterialTextureType::eMax); ++i)
		{
			const auto    texture_type{static_cast<rnd::EMaterialTextureType>(i)};
			const AssetID texture_id{payload->assetData.textureIds[texture_type]};

			if (texture_id == 0)
				continue;

			const TextureAssetHandle texture_handle{texture_asset_load(p_mngr, texture_id)};
			asset->textureDeps[texture_type] = texture_handle;

			if (const auto *texture{p_mngr.textureAssets.try_get(texture_handle)})
			{
				// This is safe because the texture's heap slot and gpu handle were pre-allocated
				rnd::material_set_texture(material_mngr, asset->material, texture_type, rnd::MaterialTexture{
											  .texture = texture->texture,
											  .stateTracker = texture->stateTracker,
											  .shaderReadHeapSlot = texture->shaderReadHeapSlot
										  });
			}
		}
		rnd::material_mark_dirty(material_mngr, asset->material);
		asset->state = EAssetState::eReady;
	}

	auto _destroy_pending_asset(EditorAssetManager &p_mngr, const PendingDestroy &p_pending_destroy) -> void
	{
		switch (p_pending_destroy.type)
		{
			case EAssetType::eTexture:
			{
				p_mngr.textureAssets.destroy(TextureAssetHandle{p_pending_destroy.handle});
				break;
			}
			case EAssetType::eMaterial:
			{
				p_mngr.materialAssets.destroy(MaterialAssetHandle{p_pending_destroy.handle});
				break;
			}
			case EAssetType::eStaticMesh:
			{
				break;
			}
			default: break;
		}
	}

	auto _destroy_job_payload(const CompletedDiskJob &p_job) -> void
	{
		switch (p_job.type)
		{
			case EAssetType::eTexture:
			{
				// Avoid deleting the default fallback texture's payload
				if (p_job.success && p_job.payload)
					delete static_cast<DecodedTexturePayload *>(p_job.payload);
				break;
			}
			case EAssetType::eMaterial:
			{
				delete static_cast<DecodedMaterialPayload *>(p_job.payload);
				break;
			}
			case EAssetType::eStaticMesh:
			{
				break;
			}
			default: break;
		}
	}

	auto asset_mngr_create(EditorAssetManager &p_out_mngr, const EditorAssetManagerDesc &p_desc, const std::filesystem::path &p_root_dir) -> void
	{
		p_out_mngr.desc = p_desc;

		asset_registry_create(p_out_mngr.registry, p_root_dir);

		p_out_mngr.textureAssets.setDestructorUserData(&p_out_mngr);
		p_out_mngr.textureAssets.setDestructorFn(+[](TextureAsset *p_data, void *p_user_data) -> void
		{
			const auto mngr{static_cast<EditorAssetManager *>(p_user_data)};

			TST_ASSERT_MSG(p_data->refCount == 0u, "You forgot to call texture_asset_release on one of your textures");

			gpu::resource_descriptor_heap_free_texture_slot(mngr->desc.gpuCtx, mngr->desc.resourceHeap, p_data->shaderReadHeapSlot);
			gpu::texture_destroy(mngr->desc.gpuCtx, p_data->texture);
		});

		p_out_mngr.materialAssets.setDestructorUserData(&p_out_mngr);
		p_out_mngr.materialAssets.setDestructorFn(+[](MaterialAsset *p_data, void *p_user_data) -> void
		{
			const auto mngr{static_cast<EditorAssetManager *>(p_user_data)};

			TST_ASSERT_MSG(p_data->refCount == 0u, "You forgot to call material_asset_release on one of your materials");

			rnd::material_destroy(mngr->desc.materialMngr, p_data->material);

			// Release child texture dependencies
			for (TextureAssetHandle texture: p_data->textureDeps)
			{
				if (texture.valid())
					texture_asset_release(*mngr, texture);
			}
		});

		mtx_init(&p_out_mngr.jobQueueMtx, mtx_plain);

		constexpr Array<uint32, 4u> c_error_texture_pixel_data{0xFFFF00FFu, 0xFFFF00FFu, 0x00000000u, 0x00000000u};

		Vector<uint8> pixel_data_bytes(c_error_texture_pixel_data.size_bytes());
		std::memcpy(pixel_data_bytes.data(), c_error_texture_pixel_data.data(), c_error_texture_pixel_data.size_bytes());

		p_out_mngr.errorTexturePayload = DecodedTexturePayload{.pixelData = pixel_data_bytes, .extent = {2u, 2u}, .mipLevels = 1u, .format = gpu::EFormat::eR8G8B8A8Srgb};
	}

	auto asset_mngr_destroy(EditorAssetManager &p_mngr) -> void
	{
		for (const auto &job: p_mngr.completedJobs)
			_destroy_job_payload(job);

		p_mngr.completedJobs.clear();

		for (const auto &pending: p_mngr.pendingDestroys)
			_destroy_pending_asset(p_mngr, pending);

		p_mngr.pendingDestroys.clear();

		p_mngr.materialAssets.clear();
		p_mngr.textureAssets.clear();
		p_mngr.loadedMaterials.clear();
		p_mngr.loadedTextures.clear();

		mtx_destroy(&p_mngr.jobQueueMtx);

		asset_registry_destroy(p_mngr.registry);
	}

	auto asset_mngr_update(EditorAssetManager &p_mngr) -> void
	{
		Vector<CompletedDiskJob> completed_jobs;

		mtx_lock(&p_mngr.jobQueueMtx);
		completed_jobs.swap(p_mngr.completedJobs);
		mtx_unlock(&p_mngr.jobQueueMtx);

		for (const auto &job: completed_jobs)
		{
			switch (job.type)
			{
				case EAssetType::eTexture:
				{
					_process_completed_texture_job(p_mngr, job);
					break;
				}
				case EAssetType::eMaterial:
				{
					_process_completed_material_job(p_mngr, job);
					break;
				}
				default: break;
			}

			_destroy_job_payload(job);
		}

		// Remove all unused textures
		for (auto texture_it{p_mngr.loadedTextures.begin()}; texture_it != p_mngr.loadedTextures.end();)
		{
			const TextureAsset &asset{p_mngr.textureAssets[texture_it->second]};
			if (asset.refCount == 0u && asset.state != EAssetState::eLoading && asset.state != EAssetState::eUploadingToGPU)
			{
				p_mngr.pendingDestroys.emplace_back(PendingDestroy{p_mngr.frameCounter, static_cast<uint64>(texture_it->second), EAssetType::eTexture});
				texture_it = p_mngr.loadedTextures.erase(texture_it);
			}
			else
				++texture_it;
		}

		// Remove all unused materials
		for (auto material_it{p_mngr.loadedMaterials.begin()}; material_it != p_mngr.loadedMaterials.end();)
		{
			const MaterialAsset &asset{p_mngr.materialAssets[material_it->second]};
			if (asset.refCount == 0u && asset.state != EAssetState::eLoading && asset.state != EAssetState::eUploadingToGPU)
			{
				p_mngr.pendingDestroys.emplace_back(PendingDestroy{p_mngr.frameCounter, static_cast<uint64>(material_it->second), EAssetType::eMaterial});
				material_it = p_mngr.loadedMaterials.erase(material_it);
			}
			else
				++material_it;
		}

		for (auto it{p_mngr.pendingDestroys.begin()}; it != p_mngr.pendingDestroys.end();)
		{
			if (p_mngr.frameCounter - it->frame >= c_maxFramesInFlight)
			{
				_destroy_pending_asset(p_mngr, *it);
				it = p_mngr.pendingDestroys.erase(it);
			}
			else
				++it;
		}

		++p_mngr.frameCounter;
	}

	auto texture_asset_acquire(EditorAssetManager &p_mngr, TextureAssetHandle p_handle) -> void
	{
		TextureAsset &asset{p_mngr.textureAssets[p_handle]};
		++asset.refCount;
	}

	auto texture_asset_release(EditorAssetManager &p_mngr, TextureAssetHandle p_handle) -> void
	{
		TextureAsset *asset{p_mngr.textureAssets.try_get(p_handle)};
		if (!asset)
			return;

		TST_ASSERT_MSG(asset->refCount > 0u, "Ref count is 0");
		--asset->refCount;
	}

	auto material_asset_acquire(EditorAssetManager &p_mngr, MaterialAssetHandle p_handle) -> void
	{
		MaterialAsset &asset{p_mngr.materialAssets[p_handle]};
		++asset.refCount;
	}

	auto material_asset_release(EditorAssetManager &p_mngr, MaterialAssetHandle p_handle) -> void
	{
		MaterialAsset *asset{p_mngr.materialAssets.try_get(p_handle)};
		if (!asset)
			return;

		TST_ASSERT_MSG(asset->refCount > 0u, "Ref count is 0");
		--asset->refCount;
	}

	auto texture_asset_load(EditorAssetManager &p_mngr, AssetID p_id) -> TextureAssetHandle
	{
		if (p_id == c_invalidAssetId)
			return nullptr;

		if (const auto it{p_mngr.loadedTextures.find(p_id)}; it != p_mngr.loadedTextures.end())
		{
			if (const auto asset{p_mngr.textureAssets.try_get(it->second)})
			{
				++asset->refCount;
				return it->second;
			}
		}

		const AssetMetadata *metadata{asset_registry_try_get(p_mngr.registry, p_id)};
		if (!metadata)
			return nullptr;

		TST_ASSERT_MSG(metadata->type == EAssetType::eTexture, "Texture asset's metadata is of a different type to texture!");

		const TextureImportSettings &import_settings{
			std::holds_alternative<TextureImportSettings>(metadata->importSettings) ? std::get<TextureImportSettings>(metadata->importSettings) : TextureImportSettings{}
		};

		const gpu::StateTrackerHandle state_tracker{gpu::state_tracker_register(p_mngr.desc.uploadCtx, 1u)};

		const TextureAssetHandle out_handle{
			p_mngr.textureAssets.emplace(TextureAsset{
											 .id = p_id,
											 .refCount = 1u,
											 .state = EAssetState::eLoading,
											 .texture = gpu::texture_register_null(p_mngr.desc.gpuCtx),
											 .stateTracker = state_tracker,
											 .shaderReadHeapSlot = gpu::resource_descriptor_heap_alloc_texture_slot(p_mngr.desc.gpuCtx, p_mngr.desc.resourceHeap)
										 })
		};

		gpu::state_tracker_register_ready_callback(p_mngr.desc.uploadCtx, state_tracker, [out_handle, &p_mngr]() -> void
		{
			const auto asset{p_mngr.textureAssets.try_get(out_handle)};
			if (!asset)
				return;

			asset->state        = EAssetState::eReady;
			asset->stateTracker = nullptr;
		});

		p_mngr.loadedTextures[p_id] = out_handle;

		const std::filesystem::path cache_path{
			!p_mngr.desc.cacheDirectory.empty() ? ddc_resolve_path(p_mngr.desc.cacheDirectory, ddc_hash_metadata(*metadata)) : std::filesystem::path{}
		};
		_dispatch_texture_load_job(p_mngr, p_id, import_settings, cache_path);

		return out_handle;
	}

	auto texture_asset_reimport(EditorAssetManager &p_mngr, AssetID p_id) -> bool
	{
		AssetMetadata *metadata{asset_registry_try_get(p_mngr.registry, p_id)};
		if (!metadata)
			return false;

		const std::filesystem::path texture_path{asset_registry_resolve(p_mngr.registry, p_id)};
		const std::filesystem::path metadata_path{std::filesystem::path{texture_path}.concat(".tmeta")};

		std::error_code error_code{};
		if (std::filesystem::exists(texture_path, error_code))
			metadata->sourceWriteTime = std::filesystem::last_write_time(texture_path, error_code).time_since_epoch().count();
		if (std::filesystem::exists(texture_path, error_code))
			metadata->metaWriteTime = std::filesystem::last_write_time(metadata_path, error_code).time_since_epoch().count();

		const auto loaded_it{p_mngr.loadedTextures.find(p_id)};
		if (loaded_it == p_mngr.loadedTextures.end())
			return false;

		const TextureAssetHandle texture_handle{loaded_it->second};
		TextureAsset *           asset{p_mngr.textureAssets.try_get(texture_handle)};
		if (!asset || asset->state == EAssetState::eLoading) // You cannot "reimport" an asset that is still importing
			return false;

		gpu::GPUContext *                       gpu_ctx{p_mngr.desc.gpuCtx};
		gpu::UploadContext *                    upload_ctx{p_mngr.desc.uploadCtx};
		gpu::FrameContext *                     frame_ctx{p_mngr.desc.frameCtx};
		const gpu::ResourceDescriptorHeapHandle resource_heap{p_mngr.desc.resourceHeap};

		gpu::defer_texture_deletion_n(frame_ctx, asset->texture);
		gpu::defer_texture_heap_slot_freeing_n(frame_ctx, resource_heap, asset->shaderReadHeapSlot);

		asset->texture            = gpu::texture_register_null(gpu_ctx);
		asset->shaderReadHeapSlot = gpu::resource_descriptor_heap_alloc_texture_slot(gpu_ctx, resource_heap);
		asset->stateTracker       = gpu::state_tracker_register(upload_ctx, 1u);
		asset->state              = EAssetState::eLoading;

		gpu::state_tracker_register_ready_callback(p_mngr.desc.uploadCtx, asset->stateTracker, [&p_mngr, texture_handle]() -> void
		{
			if (const auto texture{p_mngr.textureAssets.try_get(texture_handle)})
			{
				texture->state        = EAssetState::eReady;
				texture->stateTracker = nullptr;
			}
		});

		// Find all the materials referencing this texture and update them with the new gpu handles
		auto loaded_materials{p_mngr.loadedMaterials | std::views::values};
		p_mngr.materialAssets.for_each(loaded_materials, [&p_mngr, &asset, texture_handle](MaterialAsset &p_mat, uint64 p_idx) -> void
		{
			for (uint8 i{0u}; i < TST_ENUM_VAL(rnd::EMaterialTextureType::eMax); ++i)
			{
				const auto texture_type{static_cast<rnd::EMaterialTextureType>(i)};

				if (p_mat.textureDeps[texture_type] == texture_handle)
				{
					rnd::material_set_texture(p_mngr.desc.materialMngr, p_mat.material, texture_type, rnd::MaterialTexture{
												  .texture = asset->texture,
												  .stateTracker = asset->stateTracker,
												  .shaderReadHeapSlot = asset->shaderReadHeapSlot
											  });
				}
			}
		});

		const TextureImportSettings &import_settings{
			std::holds_alternative<TextureImportSettings>(metadata->importSettings) ? std::get<TextureImportSettings>(metadata->importSettings) : TextureImportSettings{}
		};

		const std::filesystem::path cache_path{
			!p_mngr.desc.cacheDirectory.empty() ? ddc_resolve_path(p_mngr.desc.cacheDirectory, ddc_hash_metadata(*metadata)) : std::filesystem::path{}
		};
		_dispatch_texture_load_job(p_mngr, p_id, import_settings, cache_path);

		return true;
	}

	auto material_asset_load(EditorAssetManager &p_mngr, AssetID p_id) -> MaterialAssetHandle
	{
		if (p_id == c_invalidAssetId)
			return nullptr;

		if (const auto it{p_mngr.loadedMaterials.find(p_id)}; it != p_mngr.loadedMaterials.end())
		{
			if (const auto asset{p_mngr.materialAssets.try_get(it->second)})
			{
				++asset->refCount;
				return it->second;
			}
		}
		const AssetMetadata *metadata{asset_registry_try_get(p_mngr.registry, p_id)};
		if (!metadata)
			return nullptr;

		TST_ASSERT_MSG(metadata->type == EAssetType::eMaterial, "Material asset's metadata is of a different type to material!");

		rnd::MaterialManager *material_mngr{p_mngr.desc.materialMngr};

		rnd::MaterialHandle rnd_material{rnd::material_create(material_mngr)};

		MaterialAsset material_asset{};
		material_asset.id       = p_id;
		material_asset.refCount = 1u;
		material_asset.state    = EAssetState::eLoading;
		material_asset.material = rnd_material;

		const MaterialAssetHandle out_handle{p_mngr.materialAssets.emplace(material_asset)};

		p_mngr.loadedMaterials[p_id] = out_handle;

		const std::filesystem::path material_path{asset_registry_resolve(p_mngr.registry, p_id)};

		// TODO: Async this
		{
			auto       payload{new DecodedMaterialPayload{}};
			const bool success{_decode_material_from_disk(material_path, payload)};

			if (!success)
			{
				delete payload;
				payload = nullptr;
			}

			mtx_lock(&p_mngr.jobQueueMtx);
			p_mngr.completedJobs.emplace_back(CompletedDiskJob{.assetId = p_id, .payload = payload, .type = EAssetType::eMaterial, .success = success});
			mtx_unlock(&p_mngr.jobQueueMtx);
		}

		return out_handle;
	}

	auto material_asset_set_texture(EditorAssetManager &p_mngr, MaterialAssetHandle p_material, TextureAssetHandle p_texture, rnd::EMaterialTextureType p_type) -> void
	{
		MaterialAsset *material{p_mngr.materialAssets.try_get(p_material)};
		if (!material)
			return;

		TextureAsset *texture{p_mngr.textureAssets.try_get(p_texture)};
		if (!texture)
			return;

		texture_asset_release(p_mngr, material->textureDeps[p_type]);
		texture_asset_acquire(p_mngr, p_texture);
		material->textureDeps[p_type] = p_texture;
		rnd::material_set_texture(p_mngr.desc.materialMngr, material->material, p_type,
								  rnd::MaterialTexture{texture->texture, texture->stateTracker, texture->shaderReadHeapSlot});
	}

	auto material_asset_create_new(EditorAssetManager &p_mngr, const std::filesystem::path &p_relative_dir, StringView p_name) -> AssetID
	{
		std::filesystem::path relative_path{p_relative_dir / std::format("{}.tmat", p_name)};
		// Rename if a file with the same name already exists
		uint32 number_suffix{0u};
		while (std::filesystem::exists(p_mngr.registry.rootDirectory / relative_path))
			relative_path = p_relative_dir / std::format("{}_({}).tmat", p_name, number_suffix);

		const std::filesystem::path absolute_path{p_mngr.registry.rootDirectory / relative_path};
		const std::filesystem::path metadata_path{std::filesystem::path{absolute_path}.concat(".tmeta")};

		if (!_material_asset_data_serialise(absolute_path, MaterialAssetData{}))
			return c_invalidAssetId;

		// Create and serialise the metadata
		const AssetID  new_id{asset_registry_register(p_mngr.registry, relative_path, EAssetType::eMaterial)};
		AssetMetadata *metadata{asset_registry_try_get(p_mngr.registry, new_id)};
		metadata->sourceWriteTime = std::filesystem::last_write_time(absolute_path).time_since_epoch().count();
		if (!asset_metadata_serialise(metadata_path, *metadata))
		{
			asset_registry_remove(p_mngr.registry, new_id);
			std::filesystem::remove(absolute_path);
			return c_invalidAssetId;
		}

		return new_id;
	}

	auto material_asset_save(EditorAssetManager &p_mngr, MaterialAssetHandle p_material) -> bool
	{
		const MaterialAsset *asset{p_mngr.materialAssets.try_get(p_material)};
		if (!asset)
			return false;

		const std::filesystem::path absolute_path{asset_registry_resolve(p_mngr.registry, asset->id)};
		if (absolute_path.empty())
			return false;

		const rnd::Material *material{rnd::material_try_get(p_mngr.desc.materialMngr, asset->material)};
		if (!material)
			return false;

		rnd::PerMaterialTextureArray<AssetID> texture_ids;

		for (uint8 i{0u}; i < static_cast<uint8_t>(rnd::EMaterialTextureType::eMax); ++i)
		{
			const auto          texture_type{static_cast<rnd::EMaterialTextureType>(i)};
			const TextureAsset *texture{p_mngr.textureAssets.try_get(asset->textureDeps[texture_type])};
			texture_ids[texture_type] = texture ? texture->id : c_invalidAssetId;
		}

		const rnd::MaterialParams &material_params{material->params};
		if (!_material_asset_data_serialise(absolute_path, MaterialAssetData{
												.albedoColour = material_params.albedoColour,
												.roughness = material_params.roughness,
												.metalness = material_params.metalness,
												.backfaceCulling = static_cast<bool>(material_params.flags & rnd::EMaterialFlagBits::eBackfaceCulling),
												.transparent = static_cast<bool>(material_params.flags & rnd::EMaterialFlagBits::eTransparent),
												.textureIds = texture_ids
											}))
		{
			return false;
		}

		if (AssetMetadata *metadata{asset_registry_try_get(p_mngr.registry, asset->id)})
			metadata->sourceWriteTime = std::filesystem::last_write_time(absolute_path).time_since_epoch().count();

		return true;
	}
}
