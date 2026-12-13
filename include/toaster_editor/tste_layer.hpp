#pragma once

#include "application.hpp"
#include "asset/editor_asset_manager.hpp"
#include "editor_camera.hpp"
#include "material_table.hpp"
#include "shader_library.hpp"

#include "scene.hpp"
#include "scene_renderer.hpp"

namespace tste
{
	struct TSTELayer
	{
		gpu::CommandAllocatorHandle singleTimeCommandAllocator;

		gpu::TextureHandle colourRenderTarget;
		uint32             colourRenderTargetHeapSlot;

		Samplers             samplers;
		ShaderLibrary        shaderLib;
		MaterialTableManager materialTableMngr;
		Scene                scene;
		SceneRenderer        sceneRenderer;

		EditorAssetManager assetMngr;

		EditorCamera                 editorCamera; // TODO: Actual first person camera that is not ripped from OEX
		PFFArray<gpu::BufferHandle>  cameraUBOs;
		PFFArray<gpu::DeviceAddress> cameraBDAs;

		MaterialAssetHandle defaultMaterial;

		TextureAssetHandle    testTexture;
		PrefabAssetHandle     testPrefab;
		// StaticMeshAssetHandle testPrefabSubAssetMesh;

		entt::entity testEntity;

		math::UInt2 viewportSize;
		bool        needResize{false};

		bool viewportHovered{false};
		bool viewportFocused{false};
	};

	auto tste_init(Application &p_app, TSTELayer &p_layer) -> void;
	auto tste_destroy(Application &p_app, TSTELayer &p_layer) -> void;
	auto tste_on_update(Application &p_app, TSTELayer &p_layer, float32 p_dt) -> void;
	auto tste_on_render(Application &p_app, TSTELayer &p_layer, gpu::CommandListHandle p_cmd) -> void;
	auto tste_on_ui_render(Application &p_app, TSTELayer &p_layer, gpu::CommandListHandle p_cmd) -> void;
	auto tste_on_event(Application &p_app, TSTELayer &p_layer, knl::Event &p_event) -> void;
}
