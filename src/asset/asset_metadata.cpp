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

	static constexpr CString c_prefabMetadataHeaderTemplate{"{{\n" "\t\"version\": 1,\n" "\t\"id\": \"0x{:016x}\",\n" "\t\"type\": \"{}\",\n" "\t\"subAssets\": [\n"};

	static constexpr CString c_subAssetEntryTemplate{"\t\t{{ \"index\": {}, \"type\": \"{}\", \"name\": \"{}\", \"id\": \"0x{:016x}\" }}{}\n"};

	static auto _escape_json_string(StringView p_str) -> String
	{
		String out;
		out.reserve(p_str.size());
		for (const char c: p_str)
		{
			switch (c)
			{
				case '"': out += "\\\"";
					break;
				case '\\': out += "\\\\";
					break;
				case '\n': out += "\\n";
					break;
				case '\r': out += "\\r";
					break;
				case '\t': out += "\\t";
					break;
				default: out.push_back(c);
					break;
			}
		}
		return out;
	}

	static auto _parse_hex_id(StringView p_str, AssetID &p_out_id) -> bool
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

	auto asset_metadata_serialise(const std::filesystem::path &p_dst_path, const AssetMetadata &p_metadata) -> bool
	{
		std::ofstream out_file{p_dst_path, std::ios::out | std::ios::trunc};
		if (!out_file.is_open())
			return false;

		if (const auto tis{std::get_if<TextureImportSettings>(&p_metadata.importSettings)})
			std::print(out_file, c_textureMetadataTemplate, p_metadata.id, asset_type_to_string(p_metadata.type), tis->srgb, tis->generateMips);
		else if (const auto pis{std::get_if<PrefabImportSettings>(&p_metadata.importSettings)})
		{
			std::print(out_file, c_prefabMetadataHeaderTemplate, p_metadata.id, asset_type_to_string(p_metadata.type));

			for (uint64 i{0u}; i < pis->subAssets.size(); ++i)
			{
				const SubAssetEntry &entry{pis->subAssets[i]};
				const CString        comma{(i + 1u < pis->subAssets.size()) ? "," : ""};
				const String         escaped_name{_escape_json_string(entry.name)};

				std::print(out_file, c_subAssetEntryTemplate, entry.index, asset_type_to_string(entry.type), escaped_name, entry.id, comma);
			}

			std::print(out_file, "\t]\n}}\n");
		}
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

		AssetID id{c_invalidAssetId};
		if (!_parse_hex_id(id_str, id))
			return false;

		StringView type_str;
		if (doc["type"].get_string(type_str) != simdjson::SUCCESS)
			return false;

		p_out_metadata.id             = id;
		p_out_metadata.type           = asset_type_from_string(type_str);
		p_out_metadata.importSettings = asset_import_settings_default(p_out_metadata.type, "");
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
		}

		if (auto *pis{std::get_if<PrefabImportSettings>(&p_out_metadata.importSettings)})
		{
			simdjson::ondemand::array sub_assets_arr;
			if (doc["subAssets"].get_array().get(sub_assets_arr) == simdjson::SUCCESS)
			{
				for (auto elem: sub_assets_arr)
				{
					simdjson::ondemand::object entry_obj;
					if (elem.get_object().get(entry_obj) != simdjson::SUCCESS)
						continue;

					SubAssetEntry entry{};

					uint64 idx{0ull};
					if (entry_obj["index"].get_uint64().get(idx) == simdjson::SUCCESS)
						entry.index = static_cast<uint32>(idx);

					StringView sub_type_str;
					if (entry_obj["type"].get_string().get(sub_type_str) == simdjson::SUCCESS)
						entry.type = asset_type_from_string(sub_type_str);

					StringView name_str;
					if (entry_obj["name"].get_string().get(name_str) == simdjson::SUCCESS)
						entry.name = String{name_str};

					StringView sub_id_str;
					if (entry_obj["id"].get_string().get(sub_id_str) == simdjson::SUCCESS)
						_parse_hex_id(sub_id_str, entry.id);

					if (entry.id != c_invalidAssetId && entry.type != EAssetType::eMax)
						pis->subAssets.push_back(std::move(entry));
				}
			}
		}

		return true;
	}
}
