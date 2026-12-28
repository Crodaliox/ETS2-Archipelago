#pragma once

#include <SPF_Plugin.h>
#include <SPF_Manifest_API.h>

// entry points for the plugin lifecycle
void BuildManifest(SPF_Manifest_Builder_Handle* handle, const SPF_Manifest_Builder_API* api);
void OnLoad(const SPF_Load_API* loadAPI);
void OnActivated(const SPF_Core_API* coreAPI);
void OnUpdate();
void OnGameWorldReady();
void OnWorldUnloaded();
void OnUnload();
