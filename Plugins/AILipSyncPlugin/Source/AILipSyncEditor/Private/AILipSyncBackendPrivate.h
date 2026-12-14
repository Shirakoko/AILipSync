#pragma once

#include "CoreMinimal.h"

namespace AILipSync
{
    FString AbsoluteUnderProject(const FString& Path);

#if PLATFORM_WINDOWS
    FString QuoteArg(const FString& Arg);
    FString PluginRunnerPath();
    bool DownloadClaireFiles(const FString& Directory, FString& Message, bool& bEngineReady);
#endif
}
