// Included inside TSAVWire::FPreRuns. Each run owns a pair of sockets,
// including an unconnected output on the last cabinet of every chain.
FString PanelRoutes(ATSAVLEDWall* Wall,const TSAVNovaStar::FProcessor& P,
    const TSAVNovaStar::FExtender* Fiber,const FString& Mode,int32 CircuitSize,
    int32 UserLimit,int32 LoomSize,ATSAVVideoSwitcher* Router)
{
    using namespace TSAVNovaStar;
    const bool Optical=Mode==TEXT("fiber"),Multi=Mode==TEXT("multi");
    if(!Optical && !Multi && Mode!=TEXT("stage"))return TEXT("Choose a transport.");
    if(Optical && (!Fiber || !Compatible(P,*Fiber)))return TEXT("Choose a compatible optical converter.");
    if(!Optical && RequiresFiber(P))return TEXT("This output configuration needs an optical converter.");
    if(Wall->PanelLinks.IsEmpty())return TEXT("Enable at least one cabinet on this wall.");
    int32 Limit=PortLimit(P,Fiber);
    if(UserLimit>0)Limit=FMath::Min(Limit,UserLimit);
    const int32 CardSize=P.PortsPerCard>0?P.PortsPerCard:P.Ports;
    const int32 Bundle=Optical?UsablePorts(P,*Fiber):Multi?FMath::Clamp(LoomSize,1,48):P.Ports;
    if(Bundle<1 || CardSize<1 || Limit<1 || P.TotalPixels<1)return TEXT("This configuration has no usable outputs.");
    const auto Size=Wall->GetEffectivePanelResolution();
    const int64 Pixels=int64(Size.X)*Size.Y;
    // Resolve and validate the complete patch before writing a single cable.
    // Disabled cabinets do not occur in PanelLinks and consume no capacity.
    TArray<FIntPoint> Requests;
    Requests.Reserve(Wall->PanelLinks.Num());
    bool Custom=false;
    for(const auto& Tile:Wall->PanelLinks)
    {
        const int32 Cell=Tile.GridPosition.Y*Wall->Columns+Tile.GridPosition.X;
        const auto Pin=Wall->CabinetDataLinks.IsValidIndex(Cell)?Wall->CabinetDataLinks[Cell]:FIntPoint::ZeroValue;
        Custom|=Pin!=FIntPoint::ZeroValue;
        Requests.Add(Pin);
    }
    TArray<TSAVCabinetPatch::FStep> Steps;
    const auto Error=TSAVCabinetPatch::Plan(P,Limit,Pixels,Requests,Steps);
    if(!Error.IsEmpty())return Error;
    CircuitSize=FMath::Clamp(CircuitSize,1,4096);
    TGuardValue<FString> Guard(WallId,Key(Wall));
    TGuardValue<FString> Area(Department,TEXT("Video"));
    const bool Flown=Wall->bFlown&&!Wall->bUseFantekTowers;
    auto Patch=ScreenPort(Wall,Flown);
    const auto Name=Patch.Name;
    const int32 First=Runs.Num();
    auto Feed=[&](const FSocketPoint& Start)
    {
        FPath Path=Start.Device.IsEmpty()?FPath(Start):ToStage(Start,Patch.P.Y);
        Path.Y(Patch.P.Y);
        if(Flown)Path.Z(Patch.P.Z);
        Path.X(Patch.P.X);Path.Z(Patch.P.Z);
        return Path;
    };
    Link(TEXT("soc"),Supply,Patch,Feed(Supply),TEXT("Video feed"),TEXT("Wall distribution"));
    if(!Multi && !Optical)Link(TEXT("cat6"),Desk,Patch,Feed(Desk),TEXT("Video network"),TEXT("Processor LAN"));

    int32 Units=0,Bundles=0,Feeds=0,Chains=0;
    int64 PortLoad=0;
    FSocketPoint LastData=Patch,LastPower=Patch;
    Values Loads,Order;
    Obj Load,BundleWire;
    const FString Model=P.Model;
    const bool Native=Optical && NativeFiber(P,*Fiber);
    for(int32 I=0;I<Steps.Num();++I)
    {
        const auto& Step=Steps[I];
        if(Custom)Order.Add(MakeShared<FJsonValueNumber>(Step.Index));
        const int32 Unit=1+(Step.Port-1)/P.Ports;
        const int32 Port=1+(Step.Port-1)%P.Ports;
        const bool Head=!I || Steps[I-1].Port!=Step.Port;
        if(Head)
        {
            const int32 Prior=I?Steps[I-1].Port-1:-1;
            const bool NewUnit=!I || Prior/P.Ports!=Unit-1;
            if(NewUnit)
            {
                ++Units;
                if(Router)
                {
                    const auto Switch=FSocketPoint::At(Router);
                    const FString In=FString::Printf(TEXT("%s %d video feed / verify adapter"),P.Model,Unit);
                    if(Multi||Optical)
                        Link(TEXT("sdi3b"),Switch,Desk,FPath(Switch),Wall->VideoBusName.ToString(),Name+TEXT(" ")+In);
                    else Link(TEXT("sdi3b"),Switch,Patch,Feed(Switch),Wall->VideoBusName.ToString(),In);
                }
            }
            // Groups begin at physical card/trunk boundaries. A sparse patch
            // may enter a trunk at lane 7 and never use its first six lanes.
            const int32 Lane=(Port-1)%CardSize;
            const int32 PriorPort=Prior%P.Ports;
            if((Multi||Optical) && (NewUnit || PriorPort/CardSize!=(Port-1)/CardSize ||
                (PriorPort%CardSize)/Bundle!=Lane/Bundle))
            {
                ++Bundles;
                BundleWire.Reset();
                const FString Tag=FString::Printf(TEXT("%s %d / %s %d"),P.Model,Unit,Optical?Fiber->Model:TEXT("Multi-Cat"),Bundles);
                const int32 Start=Runs.Num();
                Link(Optical?TEXT("opt"):TEXT("loom"),Desk,Patch,Feed(Desk),Name+TEXT(" ")+Tag,Tag+TEXT(" return"));
                if(Runs.Num()>Start)
                {
                    auto TrunkRun=AsObj(Runs.Last());
                    TrunkRun->SetStringField(TEXT("name"),Name+TEXT(" | FOH to backstage | ")+Tag);
                    auto Wire=AsObj(List(TrunkRun,TEXT("cables"))[0]);
                    BundleWire=Wire;
                    Wire->SetStringField(TEXT("media"),Optical?FString(Fiber->Model)+TEXT(" optical"):FString::Printf(TEXT("%d-way Cat trunk"),Bundle));
                }
            }
            if(Optical && BundleWire)BundleWire->SetNumberField(TEXT("qty"),FiberLinks(*Fiber,1+Lane%Bundle));
            PortLoad=0; ++Feeds;
            Load=MakeShared<FJsonObject>();
            Load->SetNumberField(TEXT("unit"),Unit);Load->SetNumberField(TEXT("port"),Port);
            Loads.Add(Wrap(Load));
        }
        PortLoad+=Pixels;
        const bool Circuit=I%CircuitSize==0;
        if(Circuit)++Chains;
        const FString DataName=FString::Printf(TEXT("%s %d / port %d"),P.Model,Unit,Port);
        const FString PowerName=FString::Printf(TEXT("Circuit %d"),Chains);
        auto Connect=[&](bool Power,bool Start,FSocketPoint& Prev,const FString& ChainName)
        {
            // Only Ethernet follows the operator's drawing. Power retains the
            // wall's original traversal, including its circuit-break locations.
            const auto& Tile=Wall->PanelLinks[Power?I:Step.Index];
            auto Cabinet=Patch;
            const FString Label=FString::Printf(TEXT("R%d C%d"),Tile.GridPosition.Y+1,Tile.GridPosition.X+1);
            Cabinet.Name=Name+TEXT(" ")+Label;
            Cabinet.P=Wall->GetActorTransform().TransformPosition(Tile.RearSocket);
            Cabinet.Local=Heading(Wall).UnrotateVector(Cabinet.P-Origin(Wall));
            if(!Power)
            {
                if(Start)Load->SetStringField(TEXT("first"),Label);
                Load->SetNumberField(TEXT("pixels"),double(PortLoad));
                Load->SetStringField(TEXT("last"),Label);
            }
            const auto& Source=Start?Patch:Prev;
            const FString Type=Power?TEXT("Power"):TEXT("Data");
            const FString Pin=Power?TEXT("TRUE1"):P.PortGbps==5?TEXT("Cat6A S/FTP"):TEXT("etherCON");
            const FString Output=Start?ChainName:Source.Name.RightChop(Name.Len()+1)+TEXT(" ")+Type+TEXT(" out");
            FPath Path(Source);
            // Both sockets are wall-local. A fixed world bend would detach
            // when the wall is moved or rotated.
            Path.Add(Cabinet.P);
            const int32 Before=Runs.Num();
            TGuardValue<bool> Jump(bPanel,true);
            Link(Power?TEXT("true1"):P.PortGbps==5?TEXT("nova5"):TEXT("nova"),Source,Cabinet,Path,Output,Label+TEXT(" ")+Type+TEXT(" in"));
            if(Before!=Runs.Num())
            {
                auto Run=AsObj(Runs.Last());
                Run->SetStringField(TEXT("name"),Name+TEXT(" | ")+ChainName+TEXT(" | ")+Label);
                Run->SetStringField(TEXT("chain"),ChainName);
                Run->SetNumberField(TEXT("panel"),Tile.LinkIndex);
                if(!Power)Run->SetNumberField(TEXT("pixels"),double(PortLoad));
            }
            // Preserve spare thru sockets for the end cabinets. No phantom cable.
            const bool End=I+1==Steps.Num() || (Power ? (I+1)%CircuitSize==0 : Steps[I+1].Port!=Step.Port);
            if(End)
            {
                Endpoint(Cabinet,MakeShared<FJsonObject>(),Label+TEXT(" ")+Type+TEXT(" out"),Pin,true);
                AsObj(Ports.Last())->SetBoolField(TEXT("spare"),true);
            }
            Prev=Cabinet;
        };
        Connect(false,Head,LastData,DataName);
        Connect(true,Circuit,LastPower,PowerName);
    }
    auto Info=MakeShared<FJsonObject>();
    Info->SetStringField(TEXT("model"),Model);
    Info->SetStringField(TEXT("mode"),Mode);
    Info->SetStringField(TEXT("extender"),Optical?Fiber->Model:TEXT(""));
    Info->SetNumberField(TEXT("units"),Units);
    if(Custom)Info->SetArrayField(TEXT("order"),Order);
    Info->SetNumberField(TEXT("ports"),Feeds);
    Info->SetNumberField(TEXT("capacity"),Limit);
    Info->SetNumberField(TEXT("circuits"),Chains);
    Info->SetNumberField(TEXT("size"),CircuitSize);
    Info->SetNumberField(TEXT("panels"),Wall->PanelLinks.Num());
    Info->SetNumberField(TEXT("tilePixels"),double(Pixels));
    Info->SetNumberField(TEXT("bundles"),Bundles);
    Info->SetNumberField(TEXT("loomSize"),LoomSize);
    Info->SetNumberField(TEXT("limit"),UserLimit);
    Info->SetNumberField(TEXT("extenders"),Optical?Bundles*(Native?1:2):0);
    Info->SetBoolField(TEXT("native"),Native);
    Info->SetArrayField(TEXT("loads"),Loads);
    if(Runs.IsValidIndex(First))AsObj(Runs[First])->SetObjectField(TEXT("wallPlan"),Info);
    return {};
}
