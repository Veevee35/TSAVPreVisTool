// Copyright TSAV. All Rights Reserved.
#pragma once
#include "CoreMinimal.h"
struct FTSAVBackdropSpec;
struct FTSAVPanelConnections
{
	static void Open(UWorld* World,const FTSAVBackdropSpec& Initial,TFunction<void(const FTSAVBackdropSpec&)> OnApply);
};
