// Copyright TSAV. All Rights Reserved.
#include "TSAVCameraPreferences.h"
#include "Misc/App.h"
#include "Misc/ConfigCacheIni.h"

namespace TSAVCameraConfig
{
	constexpr const TCHAR* Section=TEXT("EventProductionPlanner.CameraOperator");
	struct FRate {const TCHAR* Name; float FTSAVCameraPreferences::*Value;};
	constexpr FRate Rates[]={{TEXT("Pan"),&FTSAVCameraPreferences::Pan},{TEXT("Tilt"),&FTSAVCameraPreferences::Tilt},
		{TEXT("Zoom"),&FTSAVCameraPreferences::Zoom},{TEXT("Iris"),&FTSAVCameraPreferences::Iris},{TEXT("Focus"),&FTSAVCameraPreferences::Focus}};
	static_assert(UE_ARRAY_COUNT(Rates)==int32(FTSAVCameraPreferences::EAxis::Count));
}

// The same distance along a slider changes all speeds by the same ratio.
float FTSAVCameraPreferences::SliderValue(float Rate)
{
	return FMath::Loge(FMath::Clamp(Rate,Minimum,Maximum)/Minimum)/FMath::Loge(Maximum/Minimum);
}

float FTSAVCameraPreferences::SliderRate(float Value)
{
	if (Value<=0.f) return Minimum;
	if (Value>=1.f) return Maximum;
	return Minimum*FMath::Pow(Maximum/Minimum,Value);
}

FString FTSAVCameraPreferences::Percent(float Rate)
{
	return Rate<.1f ? FString::Printf(TEXT("%.2f%%"),Rate*100.f) : FString::Printf(TEXT("%.1f%%"),Rate*100.f);
}

const TCHAR* FTSAVCameraPreferences::Name(EAxis Axis)
{
	return TSAVCameraConfig::Rates[int32(Axis)].Name;
}

float FTSAVCameraPreferences::Rate(EAxis Axis) const
{
	return this->*(TSAVCameraConfig::Rates[int32(Axis)].Value);
}

void FTSAVCameraPreferences::Adjust(EAxis Axis,int32 Direction)
{
	// A quarter stop per tap. Four taps double or halve the speed.
	SetRate(Axis,Rate(Axis)*FMath::Exp2(.25f*Direction));
}

void FTSAVCameraPreferences::SetRate(EAxis Axis,float Speed)
{
	this->*(TSAVCameraConfig::Rates[int32(Axis)].Value)=FMath::Clamp(Speed,Minimum,Maximum);
}

FTSAVCameraPreferences& FTSAVCameraPreferences::Current()
{
	static FTSAVCameraPreferences Active=[]{
		FTSAVCameraPreferences S;
		if (!GConfig || GGameUserSettingsIni.IsEmpty() || FApp::IsUnattended()) return S;
		using namespace TSAVCameraConfig;
		GConfig->GetInt(Section,TEXT("Controller"),S.Slot,GGameUserSettingsIni);
		if(S.Slot<INDEX_NONE || S.Slot>3)S.Slot=INDEX_NONE;
		float DeadZone=0.f;
		if(GConfig->GetFloat(Section,TEXT("DeadZone"),DeadZone,GGameUserSettingsIni) && FMath::IsFinite(DeadZone))
			S.Dead=FMath::Clamp(DeadZone,.1f,.45f);
		bool bFineRates=false;
		GConfig->GetBool(Section,TEXT("FineRates"),bFineRates,GGameUserSettingsIni);
		for (auto R:Rates)
		{
			float V;
			// Previous versions wrote 1x for untouched controls whenever any preference changed.
			if (GConfig->GetFloat(Section,R.Name,V,GGameUserSettingsIni) && FMath::IsFinite(V) && (bFineRates || V!=1.f))
				S.*R.Value=FMath::Clamp(V,Minimum,Maximum);
		}
		GConfig->GetBool(Section,TEXT("InvertTilt"),S.bInvertTilt,GGameUserSettingsIni);
		GConfig->GetBool(Section,TEXT("SwapLeft"),S.bSwapLeft,GGameUserSettingsIni);
		GConfig->GetBool(Section,TEXT("ReverseFocus"),S.bReverseFocus,GGameUserSettingsIni);
		return S;
	}();
	return Active;
}

const FTSAVCameraPreferences& FTSAVCameraPreferences::Get(){return Current();}

void FTSAVCameraPreferences::Save(bool bFlush) const
{
	Current()=*this;
	if (!bFlush || !GConfig || GGameUserSettingsIni.IsEmpty() || FApp::IsUnattended()) return;
	using namespace TSAVCameraConfig;
	GConfig->SetInt(Section,TEXT("Controller"),Slot,GGameUserSettingsIni);
	GConfig->SetFloat(Section,TEXT("DeadZone"),Dead,GGameUserSettingsIni);
	GConfig->SetBool(Section,TEXT("FineRates"),true,GGameUserSettingsIni);
	for (auto R:Rates) GConfig->SetFloat(Section,R.Name,this->*R.Value,GGameUserSettingsIni);
	GConfig->SetBool(Section,TEXT("InvertTilt"),bInvertTilt,GGameUserSettingsIni);
	GConfig->SetBool(Section,TEXT("SwapLeft"),bSwapLeft,GGameUserSettingsIni);
	GConfig->SetBool(Section,TEXT("ReverseFocus"),bReverseFocus,GGameUserSettingsIni);
	GConfig->Flush(false,GGameUserSettingsIni);
}
