#include <SPF_Plugin.h>
#include <SPF_Manifest_API.h>

#include "core/PluginLifecycle.h"
#include "ui/NotificationManager.h"

// Entry point for the plugin. 

extern "C"
{
    SPF_PLUGIN_EXPORT bool SPF_GetManifestAPI(SPF_Manifest_API* out_api)
    {
        if (!out_api)
            return false;

        out_api->BuildManifest = BuildManifest;
        return true;
    }

    SPF_PLUGIN_EXPORT bool SPF_GetPlugin(SPF_Plugin_Exports* exports)
    {
        if (!exports)
            return false;

        exports->OnLoad = OnLoad;
        exports->OnActivated = OnActivated;
        exports->OnUnload = OnUnload;

        exports->OnUpdate = OnUpdate;

        exports->OnRegisterUI = OnRegisterUI;
        exports->OnSettingChanged = nullptr;
        exports->OnGameWorldReady = OnGameWorldReady;
        exports->OnLanguageChanged = nullptr;
        exports->OnWorldUnloaded = OnWorldUnloaded;

        return true;
    }
}
