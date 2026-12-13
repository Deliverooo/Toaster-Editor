#include "toaster_editor/asset/asset_registry.hpp"

#include <toast_lib/set.hpp>

#include <fastgltf/core.hpp>

namespace tste
{
	static auto _populate_gltf_sub_assets(const std::filesystem::path &p_absolute_path, PrefabImportSettings &p_import_settings) -> bool
	{
		fastgltf::Parser parser{};

		auto data{fastgltf::GltfDataBuffer::FromPath(p_absolute_path)};
		if (data.error() != fastgltf::Error::None)
			return false;

		auto expected{parser.loadGltf(data.get(), p_absolute_path.parent_path(), fastgltf::Options::None)};
		if (expected.error() != fastgltf::Error::None)
			return false;

		auto &asset{expected.get()};

		const auto find_existing_id{
			[&](EAssetType p_type, uint32 p_index, StringView p_name) -> AssetID
			{
				for (const auto &sub_asset: p_import_settings.subAssets)
				{
					if (sub_asset.type == p_type && sub_asset.index == p_index && sub_asset.name == p_name && sub_asset.id != c_invalidAssetId)
						return sub_asset.id;
				}

				for (const auto &sub_asset: p_import_settings.subAssets)
				{
					if (sub_asset.type == p_type && sub_asset.name == p_name && sub_asset.id != c_invalidAssetId)
						return sub_asset.id;
				}

				return asset_id_generate();
			}
		};

		Vector<SubAssetEntry> discovered;

		UnorderedSet<uint32> non_srgb_images;
		for (const auto &material: asset.materials)
		{
			if (material.normalTexture.has_value() && asset.textures[material.normalTexture->textureIndex].imageIndex.has_value())
				non_srgb_images.insert(static_cast<uint32>(asset.textures[material.normalTexture->textureIndex].imageIndex.value()));
			if (material.pbrData.metallicRoughnessTexture.has_value() && asset.textures[material.pbrData.metallicRoughnessTexture->textureIndex].imageIndex.has_value())
				non_srgb_images.insert(static_cast<uint32>(asset.textures[material.pbrData.metallicRoughnessTexture->textureIndex].imageIndex.value()));
		}

		for (uint32 i{0u}; i < static_cast<uint32>(asset.images.size()); ++i)
		{
			if (std::holds_alternative<fastgltf::sources::URI>(asset.images[i].data))
				continue;

			const String name{asset.images[i].name.empty() ? String{std::format("Embedded_Texture_({})", i)} : String{asset.images[i].name}};
			discovered.emplace_back(SubAssetEntry{
										.name = name,
										.index = i,
										.type = EAssetType::eTexture,
										.id = find_existing_id(EAssetType::eTexture, i, name),
										.importSettings = TextureImportSettings{.srgb = !non_srgb_images.contains(i), .generateMips = false}
									});
		}

		for (uint32 i{0u}; i < static_cast<uint32>(asset.materials.size()); ++i)
		{
			const String name{asset.materials[i].name.empty() ? String{std::format("Material_({})", i)} : String{asset.materials[i].name}};
			discovered.emplace_back(SubAssetEntry{.name = name, .index = i, .type = EAssetType::eMaterial, .id = find_existing_id(EAssetType::eMaterial, i, name),});
		}

		for (uint32 i{0u}; i < static_cast<uint32>(asset.meshes.size()); ++i)
		{
			const String name{asset.meshes[i].name.empty() ? String{std::format("Mesh_({})", i)} : String{asset.meshes[i].name}};
			discovered.emplace_back(SubAssetEntry{.name = name, .index = i, .type = EAssetType::eStaticMesh, .id = find_existing_id(EAssetType::eStaticMesh, i, name),});
		}

		p_import_settings.subAssets = std::move(discovered);

		return true;
	}

	auto asset_registry_create(AssetRegistry &p_out_registry, const std::filesystem::path &p_root_dir) -> void
	{
		p_out_registry.rootDirectory = p_root_dir;
	}

	auto asset_registry_destroy(AssetRegistry &p_registry) -> void
	{
		p_registry.idToMeta.clear();
		p_registry.pathKeyToId.clear();
	}

	auto asset_registry_register(AssetRegistry &p_registry, const std::filesystem::path &p_path, EAssetType p_type) -> AssetID
	{
		const AssetID new_id{asset_id_generate()};

		const String asset_name{p_path.filename().string()};
		p_registry.idToMeta[new_id] = AssetMetadata{
			.id = new_id,
			.path = p_path,
			.sourceWriteTime = 0ull,
			.type = p_type,
			.importSettings = asset_import_settings_default(p_type, asset_name)
		};
		const AssetPathKey key{asset_path_key_make(p_registry.rootDirectory, p_path)};
		p_registry.pathKeyToId[key] = new_id;

		return new_id;
	}

	auto asset_registry_remove(AssetRegistry &p_registry, AssetID p_id) -> void
	{
		const AssetMetadata *metadata{asset_registry_try_get(p_registry, p_id)};
		TST_PERMA_ASSERT_MSG(metadata, "Cannot remove invalid asset!");

		const AssetPathKey key{asset_path_key_make(p_registry.rootDirectory, metadata->path)};
		p_registry.pathKeyToId.erase(key);
		p_registry.idToMeta.erase(p_id);
	}

	auto asset_registry_get_from_path(const AssetRegistry &p_registry, const std::filesystem::path &p_path) -> AssetID
	{
		const AssetPathKey key{asset_path_key_make(p_registry.rootDirectory, p_path)};
		const auto         it{p_registry.pathKeyToId.find(key)};
		if (it == p_registry.pathKeyToId.end())
			return c_invalidAssetId;

		return it->second;
	}

	auto asset_registry_try_get(AssetRegistry &p_registry, AssetID p_id) -> AssetMetadata *
	{
		auto it{p_registry.idToMeta.find(p_id)};
		if (it == p_registry.idToMeta.end())
			return nullptr;

		return &it->second;
	}

	auto asset_registry_try_get(const AssetRegistry &p_registry, AssetID p_id) -> const AssetMetadata *
	{
		return asset_registry_try_get(const_cast<AssetRegistry &>(p_registry), p_id);
	}

	auto asset_registry_contains(const AssetRegistry &p_registry, AssetID p_id) -> bool
	{
		return p_registry.idToMeta.contains(p_id);
	}

	auto asset_registry_resolve(const AssetRegistry &p_registry, AssetID p_id) -> std::filesystem::path
	{
		const AssetMetadata *metadata{asset_registry_try_get(p_registry, p_id)};
		if (!metadata)
		{
			TST_ASSERT_MSG(false, "Cannot resolve invalid asset!");
			return "";
		}

		return p_registry.rootDirectory / metadata->path;
	}

	auto asset_registry_scan(AssetRegistry &p_registry) -> void
	{
		std::error_code error_code{};

		// We cannot scan the asset registry if the root directory does not exist.
		if (!std::filesystem::exists(p_registry.rootDirectory, error_code))
			return;

		// All of the .tmeta files whose source file does not exist.
		Vector<std::filesystem::path> orphaned_metas;

		// Verifies that there are no asset metadata files with the same asset id
		UnorderedSet<AssetID> seen_ids;

		for (const auto &entry: std::filesystem::recursive_directory_iterator{p_registry.rootDirectory, error_code})
		{
			if (!entry.is_regular_file(error_code))
				continue;

			const std::filesystem::path &absolute_path{entry.path()};
			const std::filesystem::path  extension{absolute_path.extension()};
			if (extension.empty())
				continue;

			if (extension == ".tmeta")
			{
				std::filesystem::path source_path{absolute_path};
				// .tmeta will be appended onto whatever the source file's extension already is, so to get the source path, it is the meta path without the .tmeta
				source_path.replace_extension();

				// If the metadata's corresponding source file does not exist, it is considered invalid.
				if (!std::filesystem::exists(source_path, error_code))
					orphaned_metas.push_back(absolute_path);

				continue;
			}

			const EAssetType asset_type{asset_type_from_extension(extension.string())};
			if (asset_type == EAssetType::eMax)
				continue;

			const std::filesystem::path relative_path{absolute_path.lexically_relative(p_registry.rootDirectory)};
			const AssetPathKey          path_key{asset_path_key_make(p_registry.rootDirectory, relative_path)};
			const uint64                source_write_time{static_cast<uint64>(entry.last_write_time().time_since_epoch().count())};

			std::filesystem::path metadata_path{absolute_path};
			metadata_path.concat(".tmeta");

			AssetMetadata metadata{};

			bool is_valid_metadata{false};
			bool metadata_needs_resave{false};

			if (std::filesystem::exists(metadata_path, error_code))
			{
				is_valid_metadata = asset_metadata_deserialise(metadata_path, metadata);

				if (is_valid_metadata && (metadata.id == c_invalidAssetId || seen_ids.contains(metadata.id)))
				{
					TST_ASSERT_MSG(false, "Asset metadata's id is duplicated in multiple files!");
					metadata.id           = asset_id_generate();
					metadata_needs_resave = true;
				}
			}

			if (!is_valid_metadata)
			{
				metadata.id   = asset_id_generate();
				metadata.type = asset_type;
				const String asset_name{absolute_path.filename().string()};
				metadata.importSettings = asset_import_settings_default(asset_type, asset_name);
				metadata_needs_resave   = true;
			}

			metadata.path            = relative_path;
			metadata.sourceWriteTime = source_write_time;

			if (auto pis{std::get_if<PrefabImportSettings>(&metadata.importSettings)})
			{
				if (metadata_needs_resave || pis->subAssets.empty())
				{
					if (_populate_gltf_sub_assets(absolute_path, *pis))
						metadata_needs_resave = true;
				}
			}

			if (metadata_needs_resave)
				asset_metadata_serialise(metadata_path, metadata);
			if (std::filesystem::exists(metadata_path, error_code))
				metadata.metaWriteTime = static_cast<uint64>(std::filesystem::last_write_time(metadata_path, error_code).time_since_epoch().count());

			seen_ids.insert(metadata.id);
			p_registry.idToMeta[metadata.id] = metadata;
			p_registry.pathKeyToId[path_key] = metadata.id;

			if (const auto pis{std::get_if<PrefabImportSettings>(&metadata.importSettings)})
			{
				for (const auto &sub_asset: pis->subAssets)
				{
					seen_ids.insert(sub_asset.id);
					p_registry.idToMeta[sub_asset.id] = AssetMetadata{
						.id = sub_asset.id,
						.parentId = metadata.id,
						.subAssetIndex = sub_asset.index,
						.path = metadata.path,
						.sourceWriteTime = metadata.sourceWriteTime,
						.metaWriteTime = metadata.metaWriteTime,
						.type = sub_asset.type,
						.importSettings = asset_import_settings_default(sub_asset.type, sub_asset.name)
					};
				}
			}
		}

		for (const auto &orphan: orphaned_metas)
			std::filesystem::remove(orphan, error_code);
	}
}
