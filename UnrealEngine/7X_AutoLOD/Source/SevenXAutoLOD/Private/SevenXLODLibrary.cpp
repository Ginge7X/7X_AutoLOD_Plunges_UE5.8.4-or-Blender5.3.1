#include "SevenXLODLibrary.h"
#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetToolsModule.h"
#include "Components/StaticMeshComponent.h"
#include "EditorFramework/AssetImportData.h"
#include "Engine/StaticMesh.h"
#include "Engine/StaticMeshActor.h"
#include "IMeshReductionInterfaces.h"
#include "IMeshReductionManagerModule.h"
#include "MeshDescription.h"
#include "Misc/ScopedSlowTask.h"
#include "OverlappingCorners.h"
#include "ScopedTransaction.h"
#include "StaticMeshAttributes.h"
#include "StaticMeshCompiler.h"
#include "StaticMeshOperations.h"
#include "UObject/MetaData.h"
#include "UObject/Package.h"

DEFINE_LOG_CATEGORY_STATIC(LogSevenX, Log, All);

namespace SevenX
{
static constexpr auto OriginalKey = TEXT("SevenXOriginalMesh");
static FString SourcePath(UStaticMesh* M)
{
    return M ? M->GetPackage()->GetMetaData().GetValue(M, OriginalKey) : FString();
}

struct FPart
{
    UStaticMesh* Source = nullptr;
    int32 Count = 0;
    int32 Target = 0;
    double Weight = 0;
    TUniquePtr<FMeshDescription> Reduced;
};

static bool Allocate(TArray<FPart>& Parts, int32 Budget)
{
    int64 Minimum = 0;
    double Upper = 0;
    for (FPart& P : Parts)
    {
        Minimum += FMath::Min(64, P.Count);
        P.Weight = FMath::Pow(double(P.Count), 0.82);
        Upper = FMath::Max(Upper, P.Count / P.Weight);
    }
    if (Minimum > Budget) return false;
    double Lower = 0;
    auto Assign = [&Parts](double Factor)
    {
        int64 Sum = 0;
        for (FPart& P : Parts)
        {
            P.Target = FMath::Clamp(FMath::FloorToInt(Factor * P.Weight), FMath::Min(64, P.Count), P.Count);
            Sum += P.Target;
        }
        return Sum;
    };
    if (Assign(Upper + 1) <= Budget) return true;
    for (int32 I=0; I<48; ++I)
    {
        const double Mid = (Lower + Upper) * 0.5;
        if (Assign(Mid) <= Budget) Lower = Mid;
        else Upper = Mid;
    }
    int32 Remaining = Budget - int32(Assign(Lower));
    for (FPart& P : Parts)
        if (Remaining > 0 && P.Target < P.Count) { ++P.Target; --Remaining; }
    return true;
}

static bool Simplify(FPart& P, IMeshReduction& Reducer)
{
    if (P.Count <= P.Target) return true;
    FMeshDescription Input(*P.Source->GetMeshDescription(0));
    FStaticMeshAttributes Attributes(Input);
    Attributes.Register();
    const auto& Build = P.Source->GetSourceModel(0).BuildSettings;
    EComputeNTBsFlags Flags = EComputeNTBsFlags::IgnoreDegenerateTriangles | EComputeNTBsFlags::BlendOverlappingNormals;
    if (Build.bUseMikkTSpace) Flags |= EComputeNTBsFlags::UseMikkTSpace;
    if (Build.bComputeWeightedNormals) Flags |= EComputeNTBsFlags::WeightedNTBs;
    if (Build.bRecomputeNormals) Flags |= EComputeNTBsFlags::Normals;
    if (Build.bRecomputeTangents) Flags |= EComputeNTBsFlags::Tangents;
    FStaticMeshOperations::ComputeTriangleTangentsAndNormals(Input, THRESH_POINTS_ARE_SAME);
    FStaticMeshOperations::ComputeTangentsAndNormals(Input, Flags);
    FOverlappingCorners Corners;
    FStaticMeshOperations::FindOverlappingCorners(Corners, Input, THRESH_POINTS_ARE_SAME);
    FMeshReductionSettings R;
    R.MaxNumOfTriangles = P.Target;
    R.TerminationCriterion = EStaticMeshReductionTerimationCriterion::Triangles;
    R.WeldingThreshold = 0;
    R.bRecalculateNormals = false;
    R.SilhouetteImportance = R.TextureImportance = R.ShadingImportance = EMeshFeatureImportance::Highest;
    P.Reduced = MakeUnique<FMeshDescription>();
    FMeshDescription& Output = *P.Reduced;
    FStaticMeshAttributes Result(Output);
    Result.Register();
    float Error = 0;
    Reducer.ReduceMeshDescription(Output, Error, Input, Corners, R);
    const int32 N = Output.Triangles().Num();
    if (!N || N > P.Target || Result.GetVertexInstanceUVs().GetNumChannels() < Attributes.GetVertexInstanceUVs().GetNumChannels())
        return false;
    // Do not silently lose small material islands or change slot mapping.
    for (FPolygonGroupID G : Input.PolygonGroups().GetElementIDs())
    {
        if (Input.GetPolygonGroupPolygonIDs(G).Num() &&
            (!Output.PolygonGroups().IsValid(G) || !Output.GetPolygonGroupPolygonIDs(G).Num() ||
             Attributes.GetPolygonGroupMaterialSlotNames()[G] != Result.GetPolygonGroupMaterialSlotNames()[G]))
            return false;
    }
    FStaticMeshOperations::DetermineEdgeHardnessesFromVertexInstanceNormals(Output);
    UE_LOG(LogSevenX, Display, TEXT("%s: %d -> %d tris; estimated deviation %.4g"), *P.Source->GetName(), P.Count, N, Error);
    return true;
}

static UStaticMesh* CreateLow(FPart& P)
{
    if (!P.Reduced) return P.Source;
    FString PackageName, AssetName;
    const FString Base = P.Source->GetPackage()->GetName().StartsWith(TEXT("/Game/")) ?
        P.Source->GetPackage()->GetName() : TEXT("/Game/SevenX/") + P.Source->GetName();
    FAssetToolsModule::GetModule().Get().CreateUniqueAssetName(Base, TEXT("_7X_Low"), PackageName, AssetName);
    UPackage* Package = CreatePackage(*PackageName);
    UStaticMesh* Low = DuplicateObject<UStaticMesh>(P.Source, Package, *AssetName);
    Low->SetFlags(RF_Public | RF_Standalone | RF_Transactional);
    Low->SetAssetImportData(NewObject<UAssetImportData>(Low));
    Low->SetLODGroup(NAME_None, false);
    Low->SetNumSourceModels(1);
    Low->SetMinLODIdx(0);
    Low->GetNaniteSettings().bEnabled = false;
    Low->GetSourceModel(0).ReductionSettings = FMeshReductionSettings();
    auto& Build = Low->GetSourceModel(0).BuildSettings;
    Build.bRecomputeNormals = false;
    Build.bRecomputeTangents = true;
    Low->CreateMeshDescription(0, MoveTemp(*P.Reduced));
    Low->CommitMeshDescription(0);
    Package->GetMetaData().SetValue(Low, OriginalKey, *P.Source->GetPathName());
    Low->PostEditChange();
    FStaticMeshCompilingManager::Get().FinishCompilation({Low});
    FAssetRegistryModule::AssetCreated(Low);
    Low->MarkPackageDirty();
    return Low;
}
}

TArray<UStaticMesh*> USevenXLODLibrary::ReduceMeshes(const TArray<UStaticMesh*>& Sources, int32 TriangleBudget)
{
    using namespace SevenX;
    TArray<UStaticMesh*> Unique;
    for (UStaticMesh* Mesh : Sources) if (IsValid(Mesh)) Unique.AddUnique(Mesh);
    if (Unique.IsEmpty()) return {};
    FStaticMeshCompilingManager::Get().FinishCompilation(Unique);
    auto* Reducer = FModuleManager::LoadModuleChecked<IMeshReductionManagerModule>("MeshReductionInterface").GetStaticMeshReductionInterface();
    if (!Reducer || !Reducer->IsSupported()) return {};
    TArray<FPart> Parts;
    for (UStaticMesh* Mesh : Unique)
    {
        if (!SourcePath(Mesh).IsEmpty() || !Mesh->IsMeshDescriptionValid(0) || Mesh->IsHiResMeshDescriptionValid())
        {
            UE_LOG(LogSevenX, Warning, TEXT("Unsupported input, separate HiRes source or already reduced: %s"), *Mesh->GetPathName());
            return {};
        }
        const FMeshDescription* Data = Mesh->GetMeshDescription(0);
        if (!Data || !Data->Triangles().Num()) return {};
        FPart& Part = Parts.AddDefaulted_GetRef();
        Part.Source = Mesh;
        Part.Count = Data->Triangles().Num();
    }
    if (!Allocate(Parts, FMath::Max(TriangleBudget, 64)))
    {
        UE_LOG(LogSevenX, Warning, TEXT("Too many parts for this budget. Select fewer meshes."));
        return {};
    }
    FScopedSlowTask Task(2.f * Parts.Num(), FText::FromString(TEXT("7X · 正在简化静态网格")));
    if (!IsRunningCommandlet()) Task.MakeDialog(true);
    for (auto& Part : Parts)
    {
        Task.EnterProgressFrame(1, FText::FromString(Part.Source->GetName()));
        if (Task.ShouldCancel()) return {};
        if (!Simplify(Part, *Reducer))
        {
            UE_LOG(LogSevenX, Warning, TEXT("Budget, material or UV check failed for %s. Batch cancelled."), *Part.Source->GetName());
            return {};
        }
    }
    TArray<UStaticMesh*> Results;
    for (auto& Part : Parts)
    {
        Task.EnterProgressFrame();
        Results.Add(CreateLow(Part));
    }
    return Results;
}

UStaticMesh* USevenXLODLibrary::FindOriginal(UStaticMesh* Mesh)
{
    const FString Path = SevenX::SourcePath(Mesh);
    return Path.IsEmpty() ? nullptr : LoadObject<UStaticMesh>(nullptr, *Path);
}

int32 USevenXLODLibrary::SwitchActors(const TArray<AStaticMeshActor*>& Actors, bool bRestore, int32 TriangleBudget)
{
    TArray<UStaticMesh*> Sources;
    TArray<UStaticMeshComponent*> Components;
    for (AStaticMeshActor* Actor : Actors)
    {
        if (!IsValid(Actor)) continue;
        UStaticMeshComponent* C = Actor->GetStaticMeshComponent();
        if (!C || !C->GetStaticMesh() || C->GetWorld()->IsGameWorld()) continue;
        if (SevenX::SourcePath(C->GetStaticMesh()).IsEmpty() == bRestore) continue;
        Sources.AddUnique(C->GetStaticMesh());
        Components.AddUnique(C);
    }
    if (Sources.IsEmpty()) return 0;
    TArray<UStaticMesh*> Dest;
    if (bRestore)
    {
        for (UStaticMesh* M : Sources) Dest.Add(FindOriginal(M));
    }
    else Dest = ReduceMeshes(Sources, TriangleBudget);
    if (Dest.Num() != Sources.Num()) return 0;
    const FScopedTransaction Transaction(FText::FromString(TEXT("7X · 切换静态网格")));
    int32 Changed = 0;
    for (UStaticMeshComponent* C : Components)
    {
        UStaticMesh* M = Dest[Sources.IndexOfByKey(C->GetStaticMesh())];
        if (!M || M == C->GetStaticMesh()) continue;
        C->GetOwner()->Modify();
        C->Modify();
        if (C->SetStaticMesh(M)) ++Changed;
    }
    return Changed;
}
