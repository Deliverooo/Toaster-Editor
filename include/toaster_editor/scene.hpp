#pragma once

#include <entt/entt.hpp>

#include "light_environment.hpp"
#include "asset/asset.hpp"

namespace tste
{
	struct EditorAssetManager;
	using Registry = entt::basic_registry<entt::entity, STLAllocator<entt::entity> >;

	struct Scene
	{
		TST_DEPENDS(EditorAssetManager*, assetMngr);

		String   name;
		Registry registry;

		LightEnvironment       lightEnvironment;
		EnvironmentAssetHandle currentEnvironment;
	};

	auto scene_create(Scene &p_out_scene, EditorAssetManager &p_asset_mngr, StringView p_name = "New_Scene") -> void;
	auto scene_destroy(Scene &p_scene) -> void;

	auto scene_set_environment(Scene &p_scene, EnvironmentAssetHandle p_environment) -> void;
}
