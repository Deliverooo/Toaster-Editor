#include "toaster_editor/scene.hpp"
#include "toaster_editor/asset/editor_asset_manager.hpp"

namespace tste
{
	auto scene_create(Scene &p_out_scene, EditorAssetManager &p_asset_mngr, StringView p_name) -> void
	{
		p_out_scene.assetMngr = &p_asset_mngr;

		p_out_scene.name               = p_name;
		p_out_scene.currentEnvironment = p_asset_mngr.builtinAssets.defaultEnvironment;
		environment_asset_acquire(p_asset_mngr, p_out_scene.currentEnvironment);

		light_env_create(p_out_scene.lightEnvironment, p_asset_mngr.desc.gpuCtx);
	}

	auto scene_destroy(Scene &p_scene) -> void
	{
		environment_asset_release(*p_scene.assetMngr, p_scene.currentEnvironment);

		light_env_destroy(p_scene.lightEnvironment, p_scene.assetMngr->desc.gpuCtx);
	}

	auto scene_set_environment(Scene &p_scene, EnvironmentAssetHandle p_environment) -> void
	{
		environment_asset_release(*p_scene.assetMngr, p_scene.currentEnvironment);
		environment_asset_acquire(*p_scene.assetMngr, p_environment);
		p_scene.currentEnvironment = p_environment;
	}

	auto entity_create(Scene &p_scene) -> entt::entity
	{
		return p_scene.registry.create();
	}

	auto entity_destroy(Scene &p_scene, entt::entity p_entity) -> void
	{
		p_scene.registry.destroy(p_entity);
	}
}
