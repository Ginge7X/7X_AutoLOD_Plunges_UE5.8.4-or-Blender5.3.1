#include "SevenXLODLibrary.h"
#include "Modules/ModuleManager.h"
#include "ContentBrowserModule.h"
#include "IContentBrowserSingleton.h"
#include "Editor.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "Engine/Selection.h"
#include "Framework/Notifications/NotificationManager.h"
#include "Widgets/Notifications/SNotificationList.h"
#include "Subsystems/ImportSubsystem.h"
#include "ToolMenus.h"
#include "Containers/Ticker.h"
#include "Misc/PackageName.h"
#include "MeshDescription.h"
#include "HAL/IConsoleManager.h"
#include "Framework/Docking/TabManager.h"
#include "Widgets/Docking/SDockTab.h"
#include "Widgets/Input/SButton.h"
#include "Widgets/Input/SCheckBox.h"
#include "Widgets/Input/SNumericEntryBox.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/Layout/SSeparator.h"
#include "Widgets/Text/STextBlock.h"
#include "Styling/AppStyle.h"

static const FName PanelId(TEXT("SevenXAutoLODPanel"));

class FSevenXAutoLODModule : public IModuleInterface
{
    int32 Budget = 19999;
    TAutoConsoleVariable<int32> Listen{TEXT("SevenX.AutoLOD.Import"), 0, TEXT("Enable auto reduction of new static meshes in this session")};
    bool bBusy = false;
    double LastImport = 0;
    TArray<TWeakObjectPtr<UStaticMesh>> Pending;
    FTSTicker::FDelegateHandle Handle;
    TWeakObjectPtr<UImportSubsystem> Imports;

    FText Status = FText::FromString(TEXT("多选时共用总预算，同一资产只计算一次。"));

    void Notify(FString Message)
    {
        Status = FText::FromString(Message);
        FNotificationInfo Info(FText::FromString(TEXT("7X · ") + Message));
        Info.ExpireDuration = 6.f;
        FSlateNotificationManager::Get().AddNotification(Info);
    }

    static IContentBrowserSingleton& Browser()
    {
        return FModuleManager::LoadModuleChecked<FContentBrowserModule>("ContentBrowser").Get();
    }

    void Process(const TArray<UStaticMesh*>& Sources)
    {
        if (bBusy || !GEditor || GEditor->PlayWorld) return;
        if (!Sources.Num()) { Notify(TEXT("请先在内容浏览器选中静态网格原件。")); return; }
        TGuardValue<bool> Guard(bBusy, true);
        auto Result = USevenXLODLibrary::ReduceMeshes(Sources, Budget);
        if (!Result.Num())
        {
            Notify(TEXT("本批次未处理。请检查预算、材质分区、重复减面或独立高模源。详见输出日志 LogSevenX。"));
            return;
        }
        TArray<UObject*> Generated;
        int64 Before = 0, After = 0;
        for (int32 I=0; I<Result.Num(); ++I)
        {
            Before += Sources[I]->GetMeshDescription(0)->Triangles().Num();
            After += Result[I]->GetMeshDescription(0)->Triangles().Num();
            if (Result[I] != Sources[I]) Generated.Add(Result[I]);
        }
        if (Generated.Num())
        {
            Browser().SyncBrowserToAssets(Generated);
            Notify(FString::Printf(TEXT("生成 %d 个低模，源网格 %lld → %lld 三角面。请保存新资产。"), Generated.Num(), Before, After));
        }
        else Notify(TEXT("已满足预算，沿用原模型。"));
    }

    void Selected()
    {
        TArray<FAssetData> Selection;
        Browser().GetSelectedAssets(Selection);
        TArray<UStaticMesh*> Sources;
        for (const auto& A : Selection)
            if (A.IsInstanceOf<UStaticMesh>()) if (auto* M = Cast<UStaticMesh>(A.GetAsset())) Sources.AddUnique(M);
        Process(Sources);
    }

    void Actors(bool Restore)
    {
        if (bBusy || !GEditor || GEditor->PlayWorld) return;
        TGuardValue<bool> Guard(bBusy, true);
        TArray<AStaticMeshActor*> Items;
        for (FSelectionIterator It(*GEditor->GetSelectedActors()); It; ++It)
            if (auto* A = Cast<AStaticMeshActor>(*It)) Items.Add(A);
        const int32 Count = USevenXLODLibrary::SwitchActors(Items, Restore, Budget);
        if (Count) Notify(FString::Printf(TEXT("已切换 %d 个静态网格 Actor。请检查并保存。"), Count));
        else Notify(TEXT("未切换。请检查所选静态网格 Actor、三角面预算或原件路径。"));
    }

    void AfterImport(UFactory*, UObject* Obj)
    {
        UStaticMesh* Mesh = Cast<UStaticMesh>(Obj);
        if (!Listen.GetValueOnGameThread() || bBusy || !IsValid(Mesh) || Mesh->HasAnyFlags(RF_Transient) ||
            !Mesh->GetPackage()->GetName().StartsWith(TEXT("/Game/")) ||
            FPackageName::DoesPackageExist(Mesh->GetPackage()->GetName())) return;
        Pending.AddUnique(Mesh);
        LastImport = FPlatformTime::Seconds();
    }

    bool Tick(float)
    {
        if (!Listen.GetValueOnGameThread()) { Pending.Reset(); return true; }
        if (Pending.IsEmpty() || bBusy || !GEditor || GEditor->PlayWorld ||
            IsGarbageCollecting() || IsAsyncLoading() || UE::IsSavingPackage() ||
            FPlatformTime::Seconds() - LastImport < 1.5) return true;
        TArray<UStaticMesh*> NewMeshes;
        for (auto M : Pending)
        {
            if (M.IsValid() && M->IsCompiling()) return true;
            if (M.IsValid()) NewMeshes.AddUnique(M.Get());
        }
        Pending.Reset();
        if (NewMeshes.Num()) Process(NewMeshes);
        return true;
    }

    void OpenPanel()
    {
        FGlobalTabmanager::Get()->TryInvokeTab(PanelId);
    }

    TSharedRef<SDockTab> SpawnPanel(const FSpawnTabArgs&)
    {
        auto Presets = SNew(SHorizontalBox);
        for (int32 N : {19999, 10000, 5000})
        {
            Presets->AddSlot().FillWidth(1).Padding(2,0)
            [
                SNew(SButton).HAlign(HAlign_Center).ContentPadding(FMargin(3,5))
                .Text(FText::AsNumber(N))
                .ButtonColorAndOpacity_Lambda([this,N]() -> FSlateColor {
                    return Budget == N ? FLinearColor(0.10f,0.52f,0.85f) : FLinearColor::White;
                })
                .OnClicked_Lambda([this,N](){ Budget=N; return FReply::Handled(); })
            ];
        }
        auto Action = [](const TCHAR* Label, FOnClicked Click, bool Primary=false)
        {
            return SNew(SButton).HAlign(HAlign_Center).ContentPadding(FMargin(6,7))
                .ButtonStyle(FAppStyle::Get(), Primary ? "PrimaryButton" : "Button")
                .Text(FText::FromString(Label)).OnClicked(Click);
        };
        auto Body = SNew(SVerticalBox);
        Body->AddSlot().AutoHeight().Padding(0,0,0,6)
        [
            SNew(STextBlock).Text(FText::FromString(TEXT("总三角面上限")))
            .Font(FAppStyle::GetFontStyle("BoldFont"))
        ];
        Body->AddSlot().AutoHeight()
        [
            SNew(SNumericEntryBox<int32>).MinValue(64).MaxValue(MAX_int32)
            .AllowSpin(true).MinSliderValue(64).MaxSliderValue(100000)
            .Value_Lambda([this](){ return TOptional<int32>(Budget); })
            .OnValueChanged_Lambda([this](int32 N){ Budget=FMath::Max(64,N); })
            .OnValueCommitted_Lambda([this](int32 N,ETextCommit::Type){ Budget=FMath::Max(64,N); })
        ];
        Body->AddSlot().AutoHeight().Padding(0,7,0,12)[Presets];
        Body->AddSlot().AutoHeight().Padding(0,0,0,7)
        [
            SNew(STextBlock).Text_Lambda([](){
                int32 Count=0;
                if (GEditor && GEditor->GetSelectedActors())
                    for (FSelectionIterator It(*GEditor->GetSelectedActors()); It; ++It)
                        if (Cast<AStaticMeshActor>(*It)) ++Count;
                return FText::FromString(FString::Printf(TEXT("关卡  ·  已选 %d 个静态网格 Actor"), Count));
            })
        ];
        Body->AddSlot().AutoHeight()[Action(TEXT("简化并切换选中 Actor"), FOnClicked::CreateLambda([this](){Actors(false);return FReply::Handled();}),true)];
        Body->AddSlot().AutoHeight().Padding(0,5,0,10)[Action(TEXT("切回原件"), FOnClicked::CreateLambda([this](){Actors(true);return FReply::Handled();}))];
        Body->AddSlot().AutoHeight()[SNew(SSeparator)];
        Body->AddSlot().AutoHeight().Padding(0,10,0,8)[Action(TEXT("为内容浏览器选中资产生成低模"), FOnClicked::CreateLambda([this](){Selected();return FReply::Handled();}))];
        Body->AddSlot().AutoHeight()
        [
            SNew(SCheckBox)
            .IsChecked_Lambda([this](){return Listen.GetValueOnGameThread() ? ECheckBoxState::Checked : ECheckBoxState::Unchecked;})
            .OnCheckStateChanged_Lambda([this](ECheckBoxState State){
                Listen.AsVariable()->Set(int32(State==ECheckBoxState::Checked), ECVF_SetByConsole);
                Pending.Reset();
            })
            [SNew(STextBlock).Text(FText::FromString(TEXT("自动处理新导入的网格（本次会话）")))]
        ];
        Body->AddSlot().AutoHeight().Padding(0,12,0,0)[SNew(STextBlock).AutoWrapText(true).Text_Lambda([this](){return Status;})];
        return SNew(SDockTab).TabRole(ETabRole::NomadTab)
        [
            SNew(SScrollBox)
            +SScrollBox::Slot().Padding(14)
            [SNew(SBox).IsEnabled_Lambda([this](){return !bBusy && GEditor && !GEditor->PlayWorld;})[Body]]
        ];
    }

    void Fill(UToolMenu* Menu)
    {
        auto& Assets = Menu->AddSection("SevenAssets", FText::FromString(TEXT("静态网格 · 原资产保留")));
        auto Entry = [](FToolMenuSection& Section, FName Name, const TCHAR* Label, const TCHAR* Hint, FExecuteAction Fn)
        {
            Section.AddMenuEntry(Name, FText::FromString(Label), FText::FromString(Hint), FSlateIcon(), FUIAction(Fn));
        };
        Entry(Assets, "SevenPanel", TEXT("打开减面面板"), TEXT("可浮动或停靠，自定义三角面预算。"), FExecuteAction::CreateRaw(this,&FSevenXAutoLODModule::OpenPanel));
        Entry(Assets, "SevenReduce", TEXT("为选中资产生成低模"), TEXT("输出新资产，后缀 _7X_Low，不覆盖原件。"), FExecuteAction::CreateRaw(this, &FSevenXAutoLODModule::Selected));
        Assets.AddMenuEntry("SevenImport", FText::FromString(TEXT("自动处理新导入的网格（本次会话）")),
            FText::FromString(TEXT("仅处理 /Game 下新导入、尚未保存的资产，间隔 1.5 秒分批。")), FSlateIcon(),
            FUIAction(FExecuteAction::CreateLambda([this](){ Listen.AsVariable()->Set(int32(!Listen.GetValueOnGameThread()), ECVF_SetByConsole); Pending.Reset(); }),
            FCanExecuteAction(), FIsActionChecked::CreateLambda([this](){ return Listen.GetValueOnGameThread() != 0; })), EUserInterfaceActionType::ToggleButton);
        auto& Level = Menu->AddSection("SevenLevel", FText::FromString(TEXT("关卡 · 保持变换和材质覆盖")));
        Entry(Level,"SevenActors", TEXT("简化并切换选中 Actor"), TEXT("同一资产的多个实例共用低模。"), FExecuteAction::CreateRaw(this,&FSevenXAutoLODModule::Actors,false));
        Entry(Level,"SevenRestore", TEXT("选中 Actor 切回原件"), TEXT("按原资产路径恢复，保留低模。"), FExecuteAction::CreateRaw(this,&FSevenXAutoLODModule::Actors,true));
        auto& Limits = Menu->AddSection("SevenLimits", FText::FromString(TEXT("每批三角面总预算 · 按唯一资产计")));
        for (int32 N : {19999, 10000, 5000})
        {
            Limits.AddMenuEntry(FName(*FString::Printf(TEXT("Seven%d"), N)), FText::AsNumber(N), FText::GetEmpty(), FSlateIcon(),
                FUIAction(FExecuteAction::CreateLambda([this,N](){ Budget=N; }), FCanExecuteAction(),
                FIsActionChecked::CreateLambda([this,N](){ return Budget==N; })), EUserInterfaceActionType::RadioButton);
        }
    }

    void Menus()
    {
        FToolMenuOwnerScoped Owner(this);
        UToolMenus::Get()->ExtendMenu("LevelEditor.LevelEditorToolBar.User")->FindOrAddSection("SevenXLOD")
            .AddEntry(FToolMenuEntry::InitToolBarButton("SevenXOpen",
                FUIAction(FExecuteAction::CreateRaw(this,&FSevenXAutoLODModule::OpenPanel)),
                FText::FromString(TEXT("7X 减面")),FText::FromString(TEXT("打开 7X Auto LOD 减面面板")),
                FSlateIcon(FAppStyle::GetAppStyleSetName(),"ClassIcon.StaticMesh")));
        for (const TCHAR* Name : {TEXT("LevelEditor.MainMenu.Tools"), TEXT("ContentBrowser.AssetContextMenu.StaticMesh")})
        {
            UToolMenus::Get()->ExtendMenu(Name)->FindOrAddSection("SevenXLOD").AddSubMenu(
                "SevenAutoLOD", FText::FromString(TEXT("7X Auto LOD · 自动减面")), FText::GetEmpty(),
                FNewToolMenuDelegate::CreateRaw(this, &FSevenXAutoLODModule::Fill));
        }
    }

public:
    void StartupModule() override
    {
        if (IsRunningCommandlet() || !GEditor) return;
        FGlobalTabmanager::Get()->RegisterNomadTabSpawner(PanelId,
            FOnSpawnTab::CreateRaw(this,&FSevenXAutoLODModule::SpawnPanel))
            .SetDisplayName(FText::FromString(TEXT("7X Auto LOD · 自动减面")))
            .SetMenuType(ETabSpawnerMenuType::Hidden);
        FGlobalTabmanager::Get()->RegisterDefaultTabWindowSize(PanelId,FVector2D(340,390));
        UToolMenus::RegisterStartupCallback(FSimpleMulticastDelegate::FDelegate::CreateRaw(this,&FSevenXAutoLODModule::Menus));
        Imports = GEditor->GetEditorSubsystem<UImportSubsystem>();
        if (Imports.IsValid()) Imports->OnAssetPostImport.AddRaw(this,&FSevenXAutoLODModule::AfterImport);
        Handle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateRaw(this,&FSevenXAutoLODModule::Tick),0.4f);
    }

    void ShutdownModule() override
    {
        if (Handle.IsValid()) FTSTicker::GetCoreTicker().RemoveTicker(Handle);
        if (Imports.IsValid()) Imports->OnAssetPostImport.RemoveAll(this);
        if (UObjectInitialized() && !IsRunningCommandlet())
        {
            if (FSlateApplication::IsInitialized())
            {
                if (auto Tab=FGlobalTabmanager::Get()->FindExistingLiveTab(PanelId))
                {
                    Tab->SetContent(SNullWidget::NullWidget);
                    Tab->RequestCloseTab();
                }
                FGlobalTabmanager::Get()->UnregisterNomadTabSpawner(PanelId);
            }
            UToolMenus::UnRegisterStartupCallback(this);
            UToolMenus::UnregisterOwner(this);
        }
    }
};
IMPLEMENT_MODULE(FSevenXAutoLODModule, SevenXAutoLOD)
