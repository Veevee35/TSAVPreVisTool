// Copyright TSAV. All Rights Reserved.
#pragma once
#include "CoreMinimal.h"

// Camera control has its own response curves, independent of Blocking.
struct FTSAVCameraPreferences
{
	enum class EAxis : uint8 { Pan, Tilt, Zoom, Iris, Focus, Count };
	float Pan=.2f, Tilt=.2f, Zoom=.3f, Iris=.25f, Focus=.2f;
	static constexpr float Minimum=.0001f, Maximum=3.f;
	static float SliderValue(float Rate);
	static float SliderRate(float Value);
	static FString Percent(float Rate);
	static const TCHAR* Name(EAxis Axis);
	float Rate(EAxis Axis) const;
	void SetRate(EAxis Axis,float Speed);
	void Adjust(EAxis Axis, int32 Direction);
	int32 Slot=INDEX_NONE;
	float Dead=.24f;
	bool bInvertTilt=false, bSwapLeft=false, bReverseFocus=false;
	static const FTSAVCameraPreferences& Get();
	void Save(bool bFlush=true) const;
private:
	static FTSAVCameraPreferences& Current();
};
