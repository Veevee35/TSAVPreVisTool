// Copyright TSAV. All Rights Reserved.
#include "UI/TSAVPanelConnections.h"
#include "UI/TSAVLEDWallConfiguratorWidget.h"
#include "UI/TSAVDialogStyle.h"
#include "Scene/TSAVBackdrop.h"
#include "Cable/TSAVCabinetPatch.h"
#include "Engine/GameViewportClient.h"
#include "Engine/World.h"
#include "Framework/Application/SlateApplication.h"
#include "Rendering/DrawElements.h"
#include "Styling/CoreStyle.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Layout/SBorder.h"
#include "Widgets/Layout/SBox.h"
#include "Widgets/Layout/SScaleBox.h"
#include "Widgets/SBoxPanel.h"
#include "Widgets/SCompoundWidget.h"
#include "Widgets/SLeafWidget.h"
#include "Widgets/Text/STextBlock.h"

namespace TSAVWiring
{
	using namespace TSAVDialog;
	static const FSlateBrush* Fill(){return FCoreStyle::Get().GetBrush("WhiteBrush");}
	static FSlateFontInfo Font(int32 Size){return FCoreStyle::GetDefaultFontStyle("Bold",Size);}
	static FLinearColor Tint(int32 Port)
	{
		static const FLinearColor Colors[]={{.03f,.29f,.53f},{.04f,.37f,.28f},{.50f,.21f,.04f},{.32f,.17f,.57f},{.51f,.10f,.24f}};
		return Colors[(Port-1)%UE_ARRAY_COUNT(Colors)];
	}
	struct FPatch
	{
		FTSAVBackdropSpec Wall;
		TArray<int32> Active;
		TArray<TArray<FIntPoint>> History;
		TArray<FIntPoint> Display;
		TMap<int32,int32> Count;
		FString Error;
		int32 Port=1;
		int64 Pixels=0;
		const TSAVNovaStar::FProcessor* Processor=nullptr;
		int32 Cell(int32 X,int32 Y) const {return Y*Wall.Columns+(Wall.bAudienceOrder?X:Wall.Columns-1-X);}
		bool Enabled(int32 I) const {return !Wall.PanelEdgeStyles.IsValidIndex(I) || Wall.PanelEdgeStyles[I]!=ETSAVLEDPanelEdgeStyle::Disabled;}

		explicit FPatch(const FTSAVBackdropSpec& Initial):Wall(Initial)
		{
			Pixels=int64(Wall.PanelResolutionX)*Wall.PanelResolutionY;
			Processor=&TSAVNovaStar::Processors[0];
			if (Pixels>Processor->PixelsPerPort)
				if (auto* Large=TSAVNovaStar::FindProcessor(TEXT("CX40 Pro"))) Processor=Large;
			if (Wall.CabinetDataLinks.Num()!=Wall.Columns*Wall.Rows)
				Wall.CabinetDataLinks.Init(FIntPoint::ZeroValue,Wall.Columns*Wall.Rows);
			for(int32 Y=0;Y<Wall.Rows;++Y)
				for(int32 X=0;X<Wall.Columns;++X)
				{
					const int32 I=Y*Wall.Columns+((Y%2 && Wall.LinkPattern==ETSAVLEDLinkPattern::RowsSerpentine)?Wall.Columns-1-X:X);
					if (Enabled(I)) Active.Add(I);
					else Wall.CabinetDataLinks[I]=FIntPoint::ZeroValue;
				}
			Update();
		}
		void Update()
		{
			TArray<FIntPoint> Requests;
			for (int32 I:Active) Requests.Add(Wall.CabinetDataLinks[I]);
			TArray<TSAVCabinetPatch::FStep> Plan;
			Error=TSAVCabinetPatch::Plan(*Processor,Processor->PixelsPerPort,Pixels,Requests,Plan);
			Count.Reset();
			Display.Init(FIntPoint::ZeroValue,Wall.Columns*Wall.Rows);
			if (Error.IsEmpty())
				for (const auto& Step:Plan) Display[Active[Step.Index]]=FIntPoint(Step.Port,++Count.FindOrAdd(Step.Port));
			else for (int32 I:Active)
			{
				Display[I]=Wall.CabinetDataLinks[I];
				if (Display[I].X>0) ++Count.FindOrAdd(Display[I].X);
			}
		}
		void Start()
		{
			if (History.Num()>=48) History.RemoveAt(0);
			History.Add(Wall.CabinetDataLinks);
		}
		void Undo()
		{
			if (!History.IsEmpty()){Wall.CabinetDataLinks=History.Pop();Update();}
		}
		void Clear(bool All)
		{
			Start();
			for(auto& Pin:Wall.CabinetDataLinks) if (All || Pin.X==Port) Pin=FIntPoint::ZeroValue;
			Update();
		}
		void Set(int32 I,bool Erase)
		{
			if (!Enabled(I)) return;
			auto& Pin=Wall.CabinetDataLinks[I];
			if (Pin.X==(Erase?0:Port)) return;
			int32 Next=1;
			for (const auto& Other:Wall.CabinetDataLinks) if (Other.X==Port && Other.Y<=4096) Next=FMath::Max(Next,Other.Y+1);
			const auto Before=Pin;
			if (Before.X>0) for (auto& Other:Wall.CabinetDataLinks)
				if (Other.X==Before.X && Other.Y>Before.Y) --Other.Y;
			Pin=Erase?FIntPoint::ZeroValue:FIntPoint(Port,Next);
		}
		void Snake(bool Vertical,bool Reverse)
		{
			Start();
			const int32 A=Vertical?Wall.Rows:Wall.Columns;
			const int32 B=Vertical?Wall.Columns:Wall.Rows;
			int32 N=0;
			const int32 Capacity=FMath::Max(1,int32(Processor->PixelsPerPort/Pixels));
			for (int32 J=0;J<B;++J)
				for (int32 K=0;K<A;++K)
				{
					const int32 L=((J%2!=0)!=Reverse)?A-1-K:K;
					const int32 I=Vertical?Cell(J,L):Cell(L,J);
					if (!Enabled(I)) continue;
					Wall.CabinetDataLinks[I]={Port+N/Capacity,1+N%Capacity};
					++N;
				}
			Update();
		}
	};

	class SGrid final : public SLeafWidget
	{
		TSharedPtr<FPatch> Patch;
		bool Erase=false;
		FIntPoint Last=FIntPoint(-1,-1);
		FIntPoint Hit(const FGeometry& G,const FPointerEvent& E) const
		{
			const auto XY=G.AbsoluteToLocal(E.GetScreenSpacePosition());
			return FIntPoint(FMath::FloorToInt(XY.X*Patch->Wall.Columns/G.GetLocalSize().X),
				FMath::FloorToInt(XY.Y*Patch->Wall.Rows/G.GetLocalSize().Y));
		}
		void Trace(FIntPoint To)
		{
			auto& P=*Patch;
			if(To==Last || To.X<0 || To.Y<0 || To.X>=P.Wall.Columns || To.Y>=P.Wall.Rows) return;
			if(Last.X<0) P.Set(P.Cell(To.X,To.Y),Erase);
			else
			{
				const auto Delta=To-Last;
				const int32 N=FMath::Max(FMath::Abs(Delta.X),FMath::Abs(Delta.Y));
				for(int32 K=1;K<=N;++K)
					P.Set(P.Cell(Last.X+FMath::RoundToInt(Delta.X*float(K)/N),Last.Y+FMath::RoundToInt(Delta.Y*float(K)/N)),Erase);
			}
			Last=To;
			P.Update();
			Invalidate(EInvalidateWidgetReason::Paint);
		}
	public:
		SLATE_BEGIN_ARGS(SGrid){} SLATE_END_ARGS()
		void Construct(const FArguments&,TSharedPtr<FPatch> In){ Patch=MoveTemp(In); }
		virtual FVector2D ComputeDesiredSize(float) const override {return FVector2D(880,395);}
		virtual FReply OnMouseButtonDown(const FGeometry& G,const FPointerEvent& E) override
		{
			Erase=E.GetEffectingButton()==EKeys::RightMouseButton;
			Last=FIntPoint(-1,-1);Patch->Start();Trace(Hit(G,E));
			return FReply::Handled().CaptureMouse(SharedThis(this));
		}
		virtual FReply OnMouseMove(const FGeometry& G,const FPointerEvent& E) override
		{
			if (!HasMouseCapture()) return FReply::Unhandled();
			Trace(Hit(G,E));return FReply::Handled();
		}
		virtual FReply OnMouseButtonUp(const FGeometry&,const FPointerEvent&) override { return FReply::Handled().ReleaseMouseCapture(); }
		virtual int32 OnPaint(const FPaintArgs&,const FGeometry& G,const FSlateRect&,FSlateWindowElementList& Out,
			int32 Layer,const FWidgetStyle&,bool) const override
		{
			const auto& P=*Patch;
			const float W=G.GetLocalSize().X/P.Wall.Columns,H=G.GetLocalSize().Y/P.Wall.Rows;
			TArray<FVector2f> Path;
			Path.SetNumZeroed(P.Count.FindRef(P.Port));
			for (int32 Y=0;Y<P.Wall.Rows;++Y)
				for (int32 X=0;X<P.Wall.Columns;++X)
				{
					const int32 I=P.Cell(X,Y);
					if (!P.Enabled(I)) continue;
					const auto Pin=P.Display[I];
					const auto CellColor=P.Wall.CabinetDataLinks[I].X>0?Tint(Pin.X):Surface;
					const bool Focus=Pin.X==P.Port;
					auto Box=[&](int32 At,float Pad,FLinearColor C)
					{
						FSlateDrawElement::MakeBox(Out,At,G.ToPaintGeometry(FVector2f(W-2*Pad,H-2*Pad),
							FSlateLayoutTransform(FVector2f(W*X+Pad,H*Y+Pad))),Fill(),ESlateDrawEffect::None,C);
					};
					if(Focus)Box(Layer,1,Accent);
					Box(Layer+1,Focus?2:1,CellColor);
					if (Focus && Path.IsValidIndex(Pin.Y-1)) Path[Pin.Y-1]=FVector2f((X+.5f)*W,(Y+.66f)*H);
					if (W>=29 && H>=16 && Pin.X>0)
					{
						const auto S=FString::Printf(TEXT("%d.%d"),Pin.X,Pin.Y);
						const int32 Size=FMath::Clamp(int32(FMath::Min(W/S.Len(),H*.31f)),7,13);
						FSlateDrawElement::MakeText(Out,Layer+3,G.ToPaintGeometry(FVector2f(W,H),FSlateLayoutTransform(
							FVector2f((X+.5f)*W-Size*S.Len()*.37f,Y*H+H*.28f-Size*.55f))),S,Font(Size),ESlateDrawEffect::None,Label);
					}
				}
			if (Path.Num()>1 && P.Error.IsEmpty()) FSlateDrawElement::MakeLines(Out,Layer+2,G.ToPaintGeometry(),
				Path,ESlateDrawEffect::None,FLinearColor(.9f,.95f,1,.72f),true,2.f);
			return Layer+3;
		}
	};

	class SEditor final : public SCompoundWidget
	{
		TSharedPtr<FPatch> Patch;
		TSharedPtr<SGrid> Grid;
		TWeakObjectPtr<UGameViewportClient> Host;
		TFunction<void(const FTSAVBackdropSpec&)> Apply;
		void Close(bool Save)
		{
			auto Keep=SharedThis(this);
			if(Save)
			{
				auto& W=Patch->Wall;
				if (!Patch->Error.IsEmpty()) return;
				for(int32 I:Patch->Active) if(W.CabinetDataLinks[I].X>0) W.CabinetDataLinks[I]=Patch->Display[I];
				if (!W.CabinetDataLinks.ContainsByPredicate([](FIntPoint P){return P.X>0;})) W.CabinetDataLinks.Reset();
				Apply(W);
			}
			if(Host.IsValid())Host->RemoveViewportWidgetContent(Keep);
		}
		TSharedRef<SButton> Button(const FString& Name,TFunction<void()> Call,bool Primary=false)
		{
			return SNew(SButton).ButtonStyle(ButtonStyle()).ButtonColorAndOpacity(Primary?Action:Surface)
				.ContentPadding(FMargin(14,9)).HAlign(HAlign_Center)
				.OnClicked_Lambda([this,Call]{auto Keep=SharedThis(this);Call();Grid->Invalidate(EInvalidateWidgetReason::Paint);return FReply::Handled();})
				[SNew(STextBlock).Text(FText::FromString(Name)).Font(Font(11)).ColorAndOpacity(Label)];
		}
	public:
		SLATE_BEGIN_ARGS(SEditor){} SLATE_END_ARGS()
		void Construct(const FArguments&,UGameViewportClient* View,const FTSAVBackdropSpec& Initial,TFunction<void(const FTSAVBackdropSpec&)> OnApply)
		{
			Host=View; Apply=MoveTemp(OnApply);
			Patch=MakeShared<FPatch>(Initial);
			auto P=Patch;
			auto Ports=SNew(SHorizontalBox);
			Ports->AddSlot().AutoWidth()[Button(TEXT("<"),[P]{P->Port=FMath::Max(1,P->Port-10);})];
			for(int32 I=1;I<=10;++I)
			{
				auto Index=[P,I]{return ((P->Port-1)/10)*10+I;};
				Ports->AddSlot().FillWidth(1).Padding(3,0)
					[SNew(SButton).ButtonStyle(ButtonStyle()).HAlign(HAlign_Center).VAlign(VAlign_Center)
						.ButtonColorAndOpacity_Lambda([P,Index]()->FSlateColor{return P->Port==Index()?Tint(P->Port):Surface;})
						.OnClicked_Lambda([this,P,Index]{P->Port=Index();Grid->Invalidate(EInvalidateWidgetReason::Paint);return FReply::Handled();})
						[SNew(STextBlock).ColorAndOpacity(Label).Font(Font(11)).Text_Lambda([Index]{return FText::FromString(FString::Printf(TEXT("P%d"),Index()));})]];
			}
			Ports->AddSlot().AutoWidth()[Button(TEXT(">"),[P]{P->Port=FMath::Min(4090,P->Port+10);})];
			auto Actions=SNew(SHorizontalBox);
			auto Add=[Actions](TSharedRef<SWidget> Widget){Actions->AddSlot().AutoWidth().Padding(0,0,7,0)[Widget];};
			Add(Button(TEXT("Rows  >"),[P]{P->Snake(false,false);}));
			Add(Button(TEXT("Rows  <"),[P]{P->Snake(false,true);}));
			Add(Button(TEXT("Columns down"),[P]{P->Snake(true,false);}));
			Add(Button(TEXT("Columns up"),[P]{P->Snake(true,true);}));
			Add(Button(TEXT("Clear port"),[P]{P->Clear(false);}));
			Add(Button(TEXT("Reset to auto"),[P]{P->Clear(true);}));
			Add(Button(TEXT("Undo"),[P]{P->Undo();}));
			auto Save=Button(TEXT("Apply wiring"),[this]{Close(true);},true);
			Save->SetEnabled(TAttribute<bool>::CreateLambda([P]{return P->Error.IsEmpty();}));
			ChildSlot[SNew(SBorder).BorderImage(Fill()).BorderBackgroundColor(FLinearColor(0,0,0,.8f)).Padding(14)
				[SNew(SScaleBox).Stretch(EStretch::ScaleToFit).StretchDirection(EStretchDirection::DownOnly)
				[SNew(SBox).WidthOverride(990).HeightOverride(700)
				[SNew(SBorder).BorderImage(Fill()).BorderBackgroundColor(Panel).Padding(22)
				[SNew(SVerticalBox)
					+SVerticalBox::Slot().AutoHeight()[SNew(STextBlock).Text(FText::FromString(TEXT("Screen connection   /   Ethernet ports"))).Font(Font(17)).ColorAndOpacity(Label)]
					+SVerticalBox::Slot().AutoHeight().Padding(0,6,0,14)[SNew(STextBlock).Font(Font(10)).ColorAndOpacity(Muted)
						.Text(FText::FromString(TEXT("Select an output, then click or drag through cabinets in signal order. Right-drag returns cabinets to auto. Labels show port and position.")))]
					+SVerticalBox::Slot().AutoHeight()[Ports]
					+SVerticalBox::Slot().AutoHeight().Padding(0,10)[SNew(STextBlock).Font(Font(11)).ColorAndOpacity(Accent)
						.Text_Lambda([P]{
							const int32 N=P->Count.FindRef(P->Port);
							return FText::FromString(FString::Printf(TEXT("P%d    /    %d cabinets    /    %lld of %d px     |     %s preview    /    %d active outputs    /    %d x %d px per cabinet"),
								P->Port,N,N*P->Pixels,P->Processor->PixelsPerPort,P->Processor->Model,P->Count.Num(),P->Wall.PanelResolutionX,P->Wall.PanelResolutionY));
						})]
					+SVerticalBox::Slot().FillHeight(1)[SAssignNew(Grid,SGrid,P)]
					+SVerticalBox::Slot().AutoHeight().Padding(0,10,0,6)[SNew(STextBlock).Font(Font(10)).ColorAndOpacity(Muted)
						.Text(FText::FromString(TEXT("Gray cabinets route automatically. Row and column presets replace all paths, starting at the selected port. Power follows its own route.")))]
					+SVerticalBox::Slot().AutoHeight()[Actions]
					+SVerticalBox::Slot().AutoHeight().Padding(0,14,0,0)[SNew(SHorizontalBox)
						+SHorizontalBox::Slot().FillWidth(1).Padding(0,0,12,0).VAlign(VAlign_Center)[SNew(STextBlock).AutoWrapText(true).Font(Font(10))
							.ColorAndOpacity_Lambda([P]()->FSlateColor{return P->Error.IsEmpty()?Muted:FLinearColor(1,.43f,.2f);})
							.Text_Lambda([P]{return FText::FromString(P->Error.IsEmpty()?FString(TEXT("Output numbers continue across processors. Use Cable paths to check your model and regenerate existing cables.")):P->Error);})]
						+SHorizontalBox::Slot().AutoWidth().Padding(0,0,8,0)[Button(TEXT("Cancel"),[this]{Close(false);})]
						+SHorizontalBox::Slot().AutoWidth()[Save]]
				]]]]];
		}
		virtual bool SupportsKeyboardFocus() const override {return true;}
		virtual FReply OnMouseButtonDown(const FGeometry&,const FPointerEvent&) override {return FReply::Handled();}
		virtual FReply OnKeyDown(const FGeometry&,const FKeyEvent& E) override
		{
			if(E.GetKey()==EKeys::Escape)Close(false);
			else if(E.IsControlDown() && E.GetKey()==EKeys::Z){Patch->Undo(); Grid->Invalidate(EInvalidateWidgetReason::Paint);}
			return FReply::Handled();
		}
	};
}

void FTSAVPanelConnections::Open(UWorld* World,const FTSAVBackdropSpec& Initial,TFunction<void(const FTSAVBackdropSpec&)> OnApply)
{
	auto* View=World?World->GetGameViewport():nullptr;
	if (!View || Initial.Columns<1 || Initial.Rows<1 || Initial.Columns>64 || Initial.Rows>64 ||
		Initial.PanelResolutionX<1 || Initial.PanelResolutionY<1) return;
	auto Editor=SNew(TSAVWiring::SEditor,View,Initial,MoveTemp(OnApply));
	View->AddViewportWidgetContent(Editor,415);
	FSlateApplication::Get().SetKeyboardFocus(Editor);
}

void UTSAVLEDWallConfiguratorWidget::OpenConnections()
{
	if(!ValidateDraft(false))return;
	FTSAVPanelConnections::Open(GetWorld(),PixelDraft(),[Weak=TWeakObjectPtr<UTSAVLEDWallConfiguratorWidget>(this)](const FTSAVBackdropSpec& Map)
	{
		auto* Editor=Weak.Get();
		if(!Editor || Editor->LayoutColumns!=Map.Columns || Editor->LayoutRows!=Map.Rows)return;
		Editor->CabinetDataLinks=Map.CabinetDataLinks;
		Editor->RefreshSummaryAndCanvas();
		Editor->RebuildPanelGrid();
		Editor->SetStatus(FText::FromString(TEXT("Port wiring staged. Apply the wall, then regenerate any existing panel runs in Cable paths.")),true);
	});
}
