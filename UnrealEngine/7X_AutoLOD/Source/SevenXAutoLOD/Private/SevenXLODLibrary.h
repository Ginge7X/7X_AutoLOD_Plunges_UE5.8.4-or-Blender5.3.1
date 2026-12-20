#pragma once
#include "CoreMinimal.h"
#include "Kismet/BlueprintFunctionLibrary.h"
#include "SevenXLODLibrary.generated.h"

class UStaticMesh;
class AStaticMeshActor;

UCLASS()
class USevenXLODLibrary final : public UBlueprintFunctionLibrary
{
    GENERATED_BODY()
public:
    /** One result per unique source in input order. Unchanged parts refer to the original. */
    UFUNCTION(BlueprintCallable, Category="7X|Auto LOD")
    static TArray<UStaticMesh*> ReduceMeshes(const TArray<UStaticMesh*>& Sources, int32 TriangleBudget = 19999);

    UFUNCTION(BlueprintCallable, Category="7X|Auto LOD")
    static int32 SwitchActors(const TArray<AStaticMeshActor*>& Actors, bool bRestore, int32 TriangleBudget = 19999);

    UFUNCTION(BlueprintPure, Category="7X|Auto LOD")
    static UStaticMesh* FindOriginal(UStaticMesh* Mesh);
};
