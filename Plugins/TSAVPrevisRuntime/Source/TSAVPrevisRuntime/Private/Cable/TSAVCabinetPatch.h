// Copyright TSAV. All Rights Reserved.
#pragma once
#include "CoreMinimal.h"
#include "TSAVNovaStar.inl"

namespace TSAVCabinetPatch
{
	// Linear output numbers continue across processors. The screen editor and
	// cable generator both use this planner, with the actual transport budget.
	struct FStep
	{
		int32 Index, Port, Order;
	};

	inline FString Plan(const TSAVNovaStar::FProcessor& P, int32 Limit, int64 Pixels,
		const TArray<FIntPoint>& Requests, TArray<FStep>& Steps)
	{
		Steps.Reset();
		const int32 CardSize=P.PortsPerCard>0?P.PortsPerCard:P.Ports;
		const int64 CardLimit=P.PixelsPerCard>0?P.PixelsPerCard:P.TotalPixels;
		if (P.Ports<1 || Pixels<1 || Pixels>Limit || Pixels>CardLimit || Pixels>P.TotalPixels)
			return TEXT("One panel exceeds the output budget. Check the processor and cabinet dimensions.");

		TMap<int32,int32> Ports, Cards, Units;
		auto Reserve=[&](int32 Index,int32 Port,int32 Order)
		{
			const int32 Unit=(Port-1)/P.Ports;
			const int32 Card=Unit*P.Ports+((Port-1)%P.Ports)/CardSize;
			if ((Ports.FindRef(Port)+1)*Pixels>Limit || (Cards.FindRef(Card)+1)*Pixels>CardLimit ||
				(Units.FindRef(Unit)+1)*Pixels>P.TotalPixels) return false;
			const int32 Count=++Ports.FindOrAdd(Port);
			++Cards.FindOrAdd(Card);
			++Units.FindOrAdd(Unit);
			Steps.Add({Index,Port,Order>0?Order:Count});
			return true;
		};
		// Reserve explicitly drawn paths before routing anything else. Automatic
		// links never append an unexpected cabinet to an operator's chain.
		TSet<int32> Assigned;
		TSet<FIntPoint> Positions;
		for (int32 I=0;I<Requests.Num();++I)
		{
			const FIntPoint Pin=Requests[I];
			if (Pin==FIntPoint::ZeroValue) continue;
			if (Pin.X<1 || Pin.X>4096 || Pin.Y<1 || Pin.Y>4096 || Positions.Contains(Pin))
				return TEXT("Invalid or duplicate cabinet position. Clear that port and redraw its wiring.");
			Positions.Add(Pin);
			if (!Reserve(I,Pin.X,Pin.Y))
				return FString::Printf(TEXT("Output %d exceeds the port, card or processor pixel limit. Split the chain or select a larger processor."),Pin.X);
			Assigned.Add(Pin.X);
		}
		int32 Auto=1;
		for (int32 I=0;I<Requests.Num();++I)
			if (Requests[I]==FIntPoint::ZeroValue)
				while (Assigned.Contains(Auto) || !Reserve(I,Auto,0)) ++Auto;
		Steps.StableSort([](const FStep& A,const FStep& B){
			return A.Port==B.Port ? A.Order<B.Order : A.Port<B.Port;
		});
		return {};
	}
}
