#include "toaster_editor/asset/asset_registry.hpp"

namespace tste
{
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

		p_registry.idToMeta[new_id] = AssetMetadata{
			.id = new_id,
			.path = p_path,
			.sourceWriteTime = 0ull,
			.type = p_type,
			.importSettings = asset_import_settings_default(p_type)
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
		for (const auto &entry: std::filesystem::recursive_directory_iterator{p_registry.rootDirectory})
		{
			if (!entry.is_regular_file())
				continue;

			const std::filesystem::path &path{entry.path()};
			std::filesystem::path        extension{path.extension()};
			if (extension.empty())
				continue;

			if (extension == ".tmeta")
			{
				std::filesystem::path copy{path};
				copy.replace_extension();

				if (!std::filesystem::exists(copy))
				{
					TST_ASSERT_MSG(false, ".tmeta file does not refer to an existing file!");

					std::error_code error_code{};
					std::filesystem::remove(path, error_code);
				}

				continue;
			}

			const EAssetType asset_type{asset_type_from_extension(extension.string())};

			if (asset_type == EAssetType::eMax)
				continue;

			std::filesystem::path metadata_path{path};
			metadata_path.replace_extension(extension.string() + ".tmeta");

			if (std::filesystem::exists(metadata_path))
			{
				AssetMetadata metadata;
				metadata.importSettings = asset_import_settings_default(asset_type);
				asset_metadata_deserialise(metadata_path, metadata);

				metadata.path            = path.lexically_relative(p_registry.rootDirectory);
				metadata.sourceWriteTime = entry.last_write_time().time_since_epoch().count();

				p_registry.idToMeta[metadata.id] = metadata;

				const AssetPathKey key{asset_path_key_make(p_registry.rootDirectory, path)};
				p_registry.pathKeyToId[key] = metadata.id;
			}
			else
			{
				AssetID new_id{asset_registry_register(p_registry, path.lexically_relative(p_registry.rootDirectory), asset_type)};
				asset_metadata_serialise(metadata_path, p_registry.idToMeta.at(new_id));
			}
		}
	}
}
