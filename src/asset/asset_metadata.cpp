#include "toaster_editor/asset/asset_metadata.hpp"

#include <fstream>
#include <ostream>

#include <simdjson.h>

namespace tste
{
	static constexpr CString c_defaultMetadataTemplate{"{{\n" "\t\"version\": 1,\n" "\t\"id\": \"0x{:016x}\",\n" "\t\"type\": \"{}\"\n" "}}\n"};

	static constexpr CString c_textureMetadataTemplate{
		"{{\n" "\t\"version\": 1,\n" "\t\"id\": \"0x{:016x}\",\n" "\t\"type\": \"{}\",\n" "\t\"import\": {{\n" "\t\t\"sRGB\": {},\n" "\t\t\"genMips\": {}\n" "\t}}\n"
		"}}\n"
	};

	static constexpr CString c_staticMeshMetadataTemplate{c_defaultMetadataTemplate};

	auto asset_metadata_serialise(const std::filesystem::path &p_dst_path, const AssetMetadata &p_metadata) -> bool
	{
		std::ofstream out_file{p_dst_path, std::ios::out | std::ios::trunc};
		if (!out_file.is_open())
			return false;

		if (const auto tis{std::get_if<TextureImportSettings>(&p_metadata.importSettings)})
			std::print(out_file, c_textureMetadataTemplate, p_metadata.id, asset_type_to_string(p_metadata.type), tis->srgb, tis->generateMips);
		else if (const auto smis{std::get_if<StaticMeshImportSettings>(&p_metadata.importSettings)})
			std::print(out_file, c_staticMeshMetadataTemplate, p_metadata.id, asset_type_to_string(p_metadata.type));
		else
			std::print(out_file, c_defaultMetadataTemplate, p_metadata.id, asset_type_to_string(p_metadata.type));

		return out_file.good();
	}

	auto asset_metadata_deserialise(const std::filesystem::path &p_src_path, AssetMetadata &p_out_metadata) -> bool
	{
		simdjson::padded_string json;
		if (simdjson::padded_string::load(p_src_path.string()).get(json) != simdjson::SUCCESS)
			return false;

		thread_local simdjson::ondemand::parser parser;
		simdjson::ondemand::document            doc;
		if (parser.iterate(json).get(doc) != simdjson::SUCCESS)
			return false;

		uint64 version{0ull};
		if (doc["version"].get_uint64().get(version) != simdjson::SUCCESS || version != 1ull)
			return false;

		StringView id_str;
		if (doc["id"].get_string().get(id_str) != simdjson::SUCCESS)
			return false;

		AssetID                      id{c_invalidAssetId};
		const std::from_chars_result res{std::from_chars(id_str.data() + 2ull, id_str.data() + id_str.size(), id, 16)};
		if (res.ec != std::errc{})
			return false;

		StringView type_str;
		if (doc["type"].get_string(type_str) != simdjson::SUCCESS)
			return false;

		p_out_metadata.id             = id;
		p_out_metadata.type           = asset_type_from_string(type_str);
		p_out_metadata.importSettings = asset_import_settings_default(p_out_metadata.type);
		p_out_metadata.metaWriteTime  = std::filesystem::last_write_time(p_src_path).time_since_epoch().count();

		simdjson::ondemand::object import_obj;
		if (doc["import"].get_object().get(import_obj) == simdjson::SUCCESS)
		{
			if (const auto tis{std::get_if<TextureImportSettings>(&p_out_metadata.importSettings)})
			{
				bool b{false};
				if (import_obj["sRGB"].get_bool().get(b) == simdjson::SUCCESS)
					tis->srgb = b;
				if (import_obj["genMips"].get_bool().get(b) == simdjson::SUCCESS)
					tis->generateMips = b;
			}
			else if (const auto smis{std::get_if<StaticMeshImportSettings>(&p_out_metadata.importSettings)})
			{
				// TODO: Static mesh import settings
			}
		}

		return true;
	}
}
