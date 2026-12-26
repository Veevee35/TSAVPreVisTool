// Copyright TSAV. All Rights Reserved.

#include "TSAVVideoSwitcher.h"
#include <cstring>

#include "Async/Async.h"
#include "Engine/Texture2D.h"
#include "IMediaIOCoreDeviceProvider.h"
#include "IMediaIOCoreModule.h"
#include "Misc/App.h"
#include "Misc/ScopeExit.h"
#include "Modules/ModuleManager.h"
#include "RHITypes.h"
#include "UObject/StrongObjectPtr.h"

#if PLATFORM_WINDOWS
#include "Windows/WindowsHWrapper.h"
THIRD_PARTY_INCLUDES_START
#include "Windows/AllowWindowsPlatformTypes.h"
#include <d3d11.h>
#include "Windows/HideWindowsPlatformTypes.h"
THIRD_PARTY_INCLUDES_END
#endif

namespace TSAVExternal
{
	struct FFrame
	{
		FUpdateTextureRegion2D Region;
		EPixelFormat Format = PF_Unknown;
		int32 Pitch = 0;
		TArray<uint8> Pixels;
		FString Error;
	};

#if PLATFORM_WINDOWS
	// Spout 2's public sender registry contains consecutive 256-byte names.
	// Each name identifies a separate SharedTextureInfo map. Only the first
	// four uint32s are needed. Its legacy DXGI handle is 32-bit even on Win64.
	constexpr int32 SlotSize = 256;
	struct FTextureInfo
	{
		uint32 Handle, Width, Height, Format;
	};

	// Never register ourselves, alter a sender record or keep its file mapping
	// alive when the sender exits. A busy sender can be sampled on the next scan.
	static bool ReadMap(const FString& Name, void* Out, SIZE_T MinSize, SIZE_T MaxSize)
	{
		HANDLE Mapping = OpenFileMappingW(FILE_MAP_READ, 0, *Name);
		if (!Mapping) return false;
		ON_SCOPE_EXIT { CloseHandle(Mapping); };
		const void* View = MapViewOfFile(Mapping, FILE_MAP_READ, 0, 0, 0);
		if (!View) return false;
		ON_SCOPE_EXIT { UnmapViewOfFile(View); };
		MEMORY_BASIC_INFORMATION Info{};
		if (!VirtualQuery(View, &Info, sizeof(Info)) || Info.RegionSize < MinSize) return false;
		HANDLE Mutex = OpenMutexW(SYNCHRONIZE | MUTEX_MODIFY_STATE, 0, *(Name+TEXT("_mutex")));
		ON_SCOPE_EXIT { if (Mutex) CloseHandle(Mutex); };
		if (Mutex)
		{
			const auto Lock = WaitForSingleObject(Mutex, 0);
			if (Lock != WAIT_OBJECT_0 && Lock != WAIT_ABANDONED) return false;
		}
		FMemory::Memcpy(Out, View, FMath::Min<SIZE_T>(Info.RegionSize, MaxSize));
		if (Mutex) ReleaseMutex(Mutex);
		return true;
	}

	static bool ValidName(const FString& Name)
	{
		return !Name.IsEmpty() && Name.Len() < SlotSize && !Name.Contains(TEXT("\\"))
			&& !Name.Contains(TEXT("\n")) && !Name.Contains(TEXT("\r"));
	}

	static bool SenderInfo(const FString& Name, FTextureInfo& Info)
	{
		return ValidName(Name) && ReadMap(Name, &Info, sizeof(Info), sizeof(Info))
			&& Info.Width && Info.Height;
	}

	static void ListSpout(TArray<FString>& Names)
	{
		TArray<ANSICHAR> Buffer;
		Buffer.SetNumZeroed(256*SlotSize);
		if (!ReadMap(TEXT("SpoutSenderNames"), Buffer.GetData(), SlotSize, Buffer.Num())) return;
		for (int32 Offset=0; Offset<Buffer.Num() && Buffer[Offset]; Offset+=SlotSize)
		{
			const auto* Slot = Buffer.GetData()+Offset;
			if (!std::memchr(Slot, 0, SlotSize)) continue;
			// Spout creates its mappings with the ANSI Win32 functions. Use the
			// same code page to match names on this computer, including accents.
			WCHAR Wide[SlotSize]{};
			if (!MultiByteToWideChar(CP_ACP, 0, Slot, -1, Wide, SlotSize)) continue;
			FTextureInfo Info{};
			if (SenderInfo(Wide, Info)) Names.AddUnique(Wide);
		}
		Names.Sort();
	}

	// A sender may be using DX11 or OpenGL interop even if the viewer uses
	// DX12. Import on a separate DX11 device. No immediate context is shared
	// with Unreal. Only the worker touches the device and reads GPU memory.
	class FReader
	{
	public:
		explicit FReader(const FString& Sender) : Name(Sender) {}
		~FReader() { if (Access) CloseHandle(Access); }

		void Read(FFrame& Out)
		{
			const double Now=FPlatformTime::Seconds();
			if (!Source || Now>=CheckAt)
			{
				CheckAt=Now+.20;
				FTextureInfo Next{};
				if (!SenderInfo(Name, Next))
				{
					if (Source && ++Missed < 2) return;
					Reset();
					Out.Error=TEXT("Offline");
					return;
				}
				Missed=0;
				if (!Source || Next.Handle!=Current.Handle || Next.Width!=Current.Width ||
					Next.Height!=Current.Height || Next.Format!=Current.Format)
				{
					Reset();
					if (!Open(Next, Out.Error))
					{
						Reset();
						return;
					}
					Current=Next;
				}
			}
			if (Keyed)
			{
				if (Keyed->AcquireSync(0, 1)!=S_OK) return;
			}
			else if (Access)
			{
				const auto Lock=WaitForSingleObject(Access, 1);
				if (Lock!=WAIT_OBJECT_0 && Lock!=WAIT_ABANDONED) return;
			}
			Context->CopyResource(Staging, Source);
			Context->Flush();
			if (Keyed) Keyed->ReleaseSync(0);
			else if (Access) ReleaseMutex(Access);

			D3D11_MAPPED_SUBRESOURCE Data{};
			if (FAILED(Context->Map(Staging, 0, D3D11_MAP_READ, 0, &Data)))
			{
				Reset();
				Out.Error=TEXT("Texture unavailable");
				return;
			}
			ON_SCOPE_EXIT { Context->Unmap(Staging, 0); };
			Out.Region=FUpdateTextureRegion2D(0,0,0,0,Current.Width,Current.Height);
			Out.Format=PixelFormat;
			Out.Pitch=int32(Current.Width)*BytesPerPixel;
			Out.Pixels.SetNumUninitialized(Out.Pitch*Current.Height);
			for (uint32 Y=0;Y<Current.Height;++Y)
				FMemory::Memcpy(Out.Pixels.GetData()+Y*Out.Pitch, static_cast<const uint8*>(Data.pData)+Y*Data.RowPitch, Out.Pitch);
		}

	private:
		const FString Name;
		double CheckAt=0.;
		int32 Missed=0;
		FTextureInfo Current{};
		EPixelFormat PixelFormat=PF_Unknown;
		int32 BytesPerPixel=4;
		TRefCountPtr<ID3D11Device> Device;
		TRefCountPtr<ID3D11DeviceContext> Context;
		TRefCountPtr<ID3D11Texture2D> Source, Staging;
		TRefCountPtr<IDXGIKeyedMutex> Keyed;
		HANDLE Access=nullptr;

		void Reset()
		{
			Keyed.SafeRelease();
			Source.SafeRelease();
			Staging.SafeRelease();
			if (Access) CloseHandle(Access);
			Access=nullptr;
		}

		bool Import(uint32 Handle)
		{
			const auto Shared=reinterpret_cast<HANDLE>(static_cast<UPTRINT>(Handle));
			auto TryOpen=[this,Shared] {
				return Device && SUCCEEDED(Device->OpenSharedResource(Shared, __uuidof(ID3D11Texture2D),
					reinterpret_cast<void**>(Source.GetInitReference())));
			};
			if (TryOpen()) return true;
			// On laptops the sending application may run on the other GPU.
			TRefCountPtr<IDXGIFactory1> Factory;
			if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1),reinterpret_cast<void**>(Factory.GetInitReference())))) return false;
			for (uint32 I=0;;++I)
			{
				TRefCountPtr<IDXGIAdapter1> Adapter;
				if (FAILED(Factory->EnumAdapters1(I,Adapter.GetInitReference()))) break;
				DXGI_ADAPTER_DESC1 Desc{};
				if (FAILED(Adapter->GetDesc1(&Desc)) || (Desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
				Context.SafeRelease();
				if (SUCCEEDED(D3D11CreateDevice(Adapter,D3D_DRIVER_TYPE_UNKNOWN,nullptr,0,nullptr,0,D3D11_SDK_VERSION,
					Device.GetInitReference(),nullptr,Context.GetInitReference())) && TryOpen()) return true;
			}
			return false;
		}

		bool Open(const FTextureInfo& Info,FString& Error)
		{
			Error=TEXT("Use Spout texture sharing");
			if (!Info.Handle) return false;
			Error=TEXT("Cannot open shared texture");
			if (!Import(Info.Handle)) return false;
			D3D11_TEXTURE2D_DESC Desc{};
			Source->GetDesc(&Desc);
			Error=TEXT("Unsupported Spout format");
			if (Desc.Width!=Info.Width || Desc.Height!=Info.Height || Desc.MipLevels!=1 || Desc.ArraySize!=1 ||
				Desc.SampleDesc.Count!=1 || Desc.Width>8192 || Desc.Height>8192 || Desc.Width*Desc.Height>16777216) return false;
			BytesPerPixel=4;
			switch (Desc.Format)
			{
				case DXGI_FORMAT_B8G8R8A8_UNORM:
				case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
				case DXGI_FORMAT_B8G8R8X8_UNORM: PixelFormat=PF_B8G8R8A8; break;
				case DXGI_FORMAT_R8G8B8A8_UNORM:
				case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: PixelFormat=PF_R8G8B8A8; break;
				case DXGI_FORMAT_R16G16B16A16_FLOAT: PixelFormat=PF_FloatRGBA; BytesPerPixel=8; break;
				case DXGI_FORMAT_R16G16B16A16_UNORM: PixelFormat=PF_R16G16B16A16_UNORM; BytesPerPixel=8; break;
				case DXGI_FORMAT_R10G10B10A2_UNORM: PixelFormat=PF_A2B10G10R10; break;
				default: return false;
			}
			if (Desc.MiscFlags & D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX)
			{
				if (FAILED(Source->QueryInterface(__uuidof(IDXGIKeyedMutex),reinterpret_cast<void**>(Keyed.GetInitReference())))) return false;
			}
			else Access=OpenMutexW(SYNCHRONIZE|MUTEX_MODIFY_STATE,0,*(Name+TEXT("_SpoutAccessMutex")));
			Desc.Usage=D3D11_USAGE_STAGING;
			Desc.BindFlags=Desc.MiscFlags=0;
			Desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
			Error=TEXT("Cannot allocate video frame");
			if (FAILED(Device->CreateTexture2D(&Desc,nullptr,Staging.GetInitReference()))) return false;
			Error.Reset();
			return true;
		}
	};
#endif
}

class FTSAVSpoutReceiver
{
public:
	FString Status=TEXT("Connecting");
	TStrongObjectPtr<UTexture2D> Texture;

	explicit FTSAVSpoutReceiver(const FString& Name)
	{
#if PLATFORM_WINDOWS
		Reader=MakeShared<TSAVExternal::FReader,ESPMode::ThreadSafe>(Name);
#else
		Status=TEXT("Spout requires Windows");
#endif
	}

	// At most one outstanding read per routed sender. On a busy GPU keep the
	// current frame visible and never wait for a transfer on the game thread.
	bool Tick()
	{
#if PLATFORM_WINDOWS
		auto* Previous=Texture.Get();
		const double Now=FPlatformTime::Seconds();
		if (Pending.IsValid() && Pending.IsReady())
		{
			auto Frame=Pending.Consume();
			if (!Frame->Pixels.IsEmpty())
			{
				LastFrame=Now;
				const auto W=int32(Frame->Region.Width), H=int32(Frame->Region.Height);
				if (!Previous || Previous->GetSizeX()!=W || Previous->GetSizeY()!=H || Previous->GetPixelFormat()!=Frame->Format)
				{
					Texture.Reset(UTexture2D::CreateTransient(W,H,Frame->Format,NAME_None,Frame->Pixels));
					if (auto* Target=Texture.Get())
					{
						Target->SRGB=Frame->Format==PF_B8G8R8A8 || Frame->Format==PF_R8G8B8A8;
						Target->NeverStream=true;
						Target->UpdateResource();
						Status=FString::Printf(TEXT("Live  %d x %d"),W,H);
					}
					else Status=TEXT("Texture unavailable");
				}
				else
				{
					// Keep region and pixel storage alive through the render command.
					Previous->UpdateTextureRegions(0,1,&Frame->Region,Frame->Pitch,Frame->Pitch/W,
						Frame->Pixels.GetData(),[Frame](uint8*,const FUpdateTextureRegion2D*){});
				}
			}
			else if (!Frame->Error.IsEmpty() || Now-LastFrame>1.)
			{
				Texture.Reset();
				Status=Frame->Error.IsEmpty() ? TEXT("No signal") : Frame->Error;
				NextRead=Now+.5;
			}
		}
		if (!Pending.IsValid() && Now>=NextRead)
		{
			Pending=Async(EAsyncExecution::ThreadPool,[Device=Reader]{
				auto Frame=MakeShared<TSAVExternal::FFrame,ESPMode::ThreadSafe>();
				Device->Read(*Frame);
				return Frame;
			});
		}
		return Previous!=Texture.Get();
#else
		return false;
#endif
	}

private:
#if PLATFORM_WINDOWS
	TSharedPtr<TSAVExternal::FReader,ESPMode::ThreadSafe> Reader;
	TFuture<TSharedRef<TSAVExternal::FFrame,ESPMode::ThreadSafe>> Pending;
	double NextRead=0.,LastFrame=FPlatformTime::Seconds();
#endif
};

void ATSAVVideoSwitcher::ListExternalSources(TArray<FString>& NDI,TArray<FString>& Spout,FString& NDIStatus,FString& SpoutStatus)
{
	const double Now=FPlatformTime::Seconds();
	if (Now>=NextExternalScan)
	{
		NextExternalScan=Now+.5;
		RecentNDI.Reset();
		RecentSpout.Reset();
		RecentNDIStatus=TEXT("NDI runtime unavailable");
		RecentSpoutStatus=TEXT("Spout requires Windows");
		// Never include actual workstation or LAN names in sample shows or QA.
		if (FApp::IsUnattended())
		{
			RecentNDIStatus=RecentSpoutStatus=TEXT("Discovery off in test mode");
		}
		else
		{
			FModuleManager::LoadModulePtr<IModuleInterface>(TEXT("NDIMedia"));
			if (IMediaIOCoreModule::IsAvailable())
			{
				auto* Provider=IMediaIOCoreModule::Get().GetDeviceProvider(TEXT("NDI"));
				if (Provider)
				{
					const FString Local=FString(FPlatformProcess::ComputerName())+TEXT(" (");
					const auto Devices=Provider->GetDevices();
					for (const auto& Device : Devices)
					{
						const auto Name=Device.DeviceName.ToString().TrimStartAndEnd();
						if (Name.IsEmpty() || Device.DeviceName.IsNone()) continue;
						// Unreal also reports localhost aliases for local broadcasts.
						if (Name.StartsWith(TEXT("localhost (")) && Devices.ContainsByPredicate([&](const FMediaIODevice& Other){
							return Other.DeviceName.ToString().Equals(Local+Name.RightChop(11),ESearchCase::IgnoreCase);
						})) continue;
						RecentNDI.AddUnique(Name);
					}
					RecentNDI.Sort();
					RecentNDIStatus=RecentNDI.IsEmpty() ? TEXT("No NDI broadcasts found") : TEXT("");
				}
			}
#if PLATFORM_WINDOWS
			TSAVExternal::ListSpout(RecentSpout);
			RecentSpoutStatus=RecentSpout.IsEmpty() ? TEXT("No local Spout senders") : TEXT("");
#endif
		}
	}
	NDI=RecentNDI;
	Spout=RecentSpout;
	NDIStatus=RecentNDIStatus;
	SpoutStatus=RecentSpoutStatus;
}

FGuid ATSAVVideoSwitcher::AddExternalInput(const FString& Url,const FText& Label)
{
	const bool bSpout=Url.StartsWith(TEXT("spout://"));
	if (!bSpout && !Url.StartsWith(TEXT("ndi://"))) return {};
	const FString Sender=Url.RightChop(bSpout?8:6).TrimStartAndEnd();
	if (Sender.IsEmpty() || Sender.Len()>(bSpout?255:1023) || Sender.Contains(TEXT("\n")) ||
		Sender.Contains(TEXT("\r")) || (bSpout && Sender.Contains(TEXT("\\")))) return {};
	const FString Endpoint=(bSpout ? TEXT("spout://") : TEXT("ndi://"))+Sender;
	for (const auto& Existing : Inputs)
	{
		if (Existing.Kind==ETSAVVideoInputKind::StreamUrl &&
			Existing.StreamUrl.Equals(Endpoint,bSpout ? ESearchCase::CaseSensitive : ESearchCase::IgnoreCase))
			return Existing.InputId;
	}
	// Manual and discovered entries share the same explicit routing behavior.
	Modify();
	auto& Input=Inputs.AddDefaulted_GetRef();
	const FGuid Id=Input.InputId=FGuid::NewGuid();
	Input.Label=Label.IsEmpty()?FText::FromString((bSpout?TEXT("Spout  |  "):TEXT("NDI  |  "))+Sender):Label;
	Input.Kind=ETSAVVideoInputKind::StreamUrl;
	Input.StreamUrl=Endpoint;
	OnInputsChanged.Broadcast();
	return Id;
}

FString ATSAVVideoSwitcher::GetExternalStatus(FGuid InputId)
{
	if (const auto* Receiver=SpoutReceivers.Find(InputId)) return (*Receiver)->Status;
	const auto* Input=FindInput(InputId);
	if (!Input || Input->Kind!=ETSAVVideoInputKind::StreamUrl) return {};
	const bool bSpout=Input->StreamUrl.StartsWith(TEXT("spout://"));
	if (!bSpout && !Input->StreamUrl.StartsWith(TEXT("ndi://"))) return {};
	if (FPlatformTime::Seconds()>=NextExternalScan)
	{
		TArray<FString> NDI,Spout;
		FString NDIStatus,SpoutStatus;
		ListExternalSources(NDI,Spout,NDIStatus,SpoutStatus);
	}
	const auto& Sources=bSpout ? RecentSpout : RecentNDI;
	const FString Name=Input->StreamUrl.RightChop(bSpout ? 8 : 6);
	return Sources.ContainsByPredicate([&](const FString& Source){
		return Source.Equals(Name,bSpout ? ESearchCase::CaseSensitive : ESearchCase::IgnoreCase);
	}) ? TEXT("Available") : TEXT("Offline");
}

void ATSAVVideoSwitcher::UpdateSpoutReceivers(const TSet<FGuid>& Active)
{
	for (auto It=SpoutReceivers.CreateIterator(); It; ++It)
		if (!Active.Contains(It.Key())) It.RemoveCurrent();
	if (FApp::CanEverRender() && !FApp::IsUnattended())
	{
		for (const auto& Id : Active)
			if (!SpoutReceivers.Contains(Id))
				if (const auto* Input=FindInput(Id))
					SpoutReceivers.Add(Id,MakeShared<FTSAVSpoutReceiver>(Input->StreamUrl.RightChop(8)));
	}
	SetActorTickEnabled(!SpoutReceivers.IsEmpty() || IsNDIProgramActive());
}

void ATSAVVideoSwitcher::TickSpoutReceivers()
{
	TArray<FName,TInlineAllocator<4>> Rebind;
	for (const auto& Pair : SpoutReceivers)
		if (Pair.Value->Tick())
			for (const auto& Bus : Buses)
				if (Bus.SelectedInputId==Pair.Key) Rebind.Add(Bus.Name);
	for (const auto Bus : Rebind) BroadcastBusChanged(Bus);
}

UTexture* ATSAVVideoSwitcher::GetSpoutTexture(FGuid Id) const
{
	const auto* Receiver=SpoutReceivers.Find(Id);
	return Receiver ? (*Receiver)->Texture.Get() : nullptr;
}

#if !UE_BUILD_SHIPPING
bool ATSAVVideoSwitcher::ValidateExternalInputsOffline()
{
	if (!FApp::IsUnattended() || IsNDIProgramActive()) return false;
	const auto Original=CaptureTSAVState();
	const auto Routes=Buses;
	const auto SameRoutes=[&]{
		for (const auto& Bus:Routes)
			if (GetBusInputId(Bus.Name)!=Bus.SelectedInputId) return false;
		return Buses.Num()==Routes.Num();
	};
	TArray<FString> NDI,Spout;
	FString A,B;
	ListExternalSources(NDI,Spout,A,B);
	if (!NDI.IsEmpty() || !Spout.IsEmpty() || CaptureTSAVState()!=Original) return false;
	const int32 Count=Inputs.Num();
	const FString N=TEXT("ndi://TSAV-QA (Test feed)");
	const FString S=TEXT("spout://TSAV-QA feed");
	const auto NI=AddExternalInput(N);
	const auto SI=AddExternalInput(S);
	const auto Selected=CaptureTSAVState();
	const auto Check=[&]{
		const auto* First=FindInput(NI);
		const auto* Second=FindInput(SI);
		return Inputs.Num()==Count+2 && First && Second && First->StreamUrl==N && Second->StreamUrl==S &&
			SameRoutes() && !RuntimeStreamSources.Contains(NI) && !SpoutReceivers.Contains(SI) && !IsNDIProgramActive();
	};
	const bool Passed=NI.IsValid() && SI.IsValid() && Check() && AddExternalInput(N)==NI &&
		AddStreamInput(FText::GetEmpty(),S)==SI && !AddExternalInput(TEXT("ndi:// ")).IsValid() &&
		!AddExternalInput(TEXT("spout://")).IsValid() && Check() && RemoveInput(NI) && RemoveInput(SI) &&
		Inputs.Num()==Count && SameRoutes() && RestoreTSAVState(Selected) && Check();
	const bool Restored=RestoreTSAVState(Original) && SameRoutes() && Inputs.Num()==Count;
	if (!Passed || !Restored) return false;
	UE_LOG(LogTemp,Display,TEXT("TSAV_EXTERNAL_INPUTS_PASS optIn=1 duplicates=0 routes=unchanged reload=1"));
	return true;
}

bool ATSAVVideoSwitcher::ValidateSpoutReceiverOffline()
{
#if PLATFORM_WINDOWS
	if (!FApp::IsUnattended()) return false;
	// Exercise the Spout 2 wire format and an actual shared DirectX texture
	// without registering a sender or opening anything belonging to another app.
	using namespace TSAVExternal;
	const FString Key=TEXT("TSAV-Test-")+FGuid::NewGuid().ToString();
	auto Failure=[](const TCHAR* Step) {
		UE_LOG(LogTemp,Error,TEXT("TSAV_SPOUT_OFFLINE_FAIL %s"),Step);
		return false;
	};
	TRefCountPtr<ID3D11Device> Device;
	TRefCountPtr<ID3D11DeviceContext> Context;
	if (FAILED(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,0,nullptr,0,D3D11_SDK_VERSION,
			Device.GetInitReference(),nullptr,Context.GetInitReference()))) return Failure(TEXT("DX11 device"));
	D3D11_TEXTURE2D_DESC Desc{};
	Desc.Width=96;
	Desc.Height=54;
	Desc.MipLevels=Desc.ArraySize=Desc.SampleDesc.Count=1;
	Desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
	Desc.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;
	Desc.MiscFlags=D3D11_RESOURCE_MISC_SHARED;
	TRefCountPtr<ID3D11Texture2D> Video;
	TRefCountPtr<IDXGIResource> Shared;
	HANDLE Handle=nullptr;
	if (FAILED(Device->CreateTexture2D(&Desc,nullptr,Video.GetInitReference())) ||
		FAILED(Video->QueryInterface(__uuidof(IDXGIResource),reinterpret_cast<void**>(Shared.GetInitReference()))) ||
		FAILED(Shared->GetSharedHandle(&Handle))) return Failure(TEXT("Shared video texture"));
	HANDLE Mapping=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,280,*Key);
	if (!Mapping) return Failure(TEXT("Create mapping"));
	ON_SCOPE_EXIT { CloseHandle(Mapping); };
	void* View=MapViewOfFile(Mapping,FILE_MAP_WRITE,0,0,280);
	if (!View) return Failure(TEXT("Map metadata"));
	ON_SCOPE_EXIT { UnmapViewOfFile(View); };
	const FTextureInfo Info{uint32(reinterpret_cast<UPTRINT>(Handle)),Desc.Width,Desc.Height,uint32(Desc.Format)};
	FMemory::Memcpy(View,&Info,sizeof(Info));

	FReader Reader(Key);
	// A flush submits the update, but a second device can read the preceding
	// frame until the producer GPU has completed it. Fence this test sender.
	D3D11_QUERY_DESC QueryDesc{};
	QueryDesc.Query=D3D11_QUERY_EVENT;
	TRefCountPtr<ID3D11Query> Written;
	if (FAILED(Device->CreateQuery(&QueryDesc,Written.GetInitReference()))) return Failure(TEXT("Create frame fence"));
	for (uint8 Marker : {uint8(71),uint8(197)})
	{
		TArray<uint8> Pattern;
		Pattern.Init(Marker,Desc.Width*Desc.Height*4);
		Pattern[0]=10;
		Pattern.Last()=234;
		Context->UpdateSubresource(Video,0,nullptr,Pattern.GetData(),Desc.Width*4,0);
		Context->End(Written);
		Context->Flush();
		const double Deadline=FPlatformTime::Seconds()+2.0;
		HRESULT Ready;
		while ((Ready=Context->GetData(Written,nullptr,0,0))==S_FALSE && FPlatformTime::Seconds()<Deadline)
			FPlatformProcess::SleepNoStats(.001f);
		if (Ready!=S_OK) return Failure(TEXT("Shared frame not ready"));
		TSAVExternal::FFrame Result;
		Reader.Read(Result);
		if (Result.Format!=PF_B8G8R8A8 || Result.Pixels!=Pattern)
		{
			UE_LOG(LogTemp,Error,TEXT("Spout test frame=%d format=%d count=%d first=%d middle=%d last=%d"),
				Marker,int32(Result.Format),Result.Pixels.Num(),Result.Pixels.IsEmpty()?-1:Result.Pixels[0],
				Result.Pixels.IsEmpty()?-1:Result.Pixels[Result.Pixels.Num()/2],Result.Pixels.IsEmpty()?-1:Result.Pixels.Last());
			return Failure(Result.Error.IsEmpty()?TEXT("Shared pixel mismatch"):*Result.Error);
		}
	}
	UE_LOG(LogTemp,Display,TEXT("TSAV_SPOUT_OFFLINE_PASS frames=2 shared=DX11 registered=0"));
#endif
	return true;
}
#endif
