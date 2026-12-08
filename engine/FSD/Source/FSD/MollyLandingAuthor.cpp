// Cook a host-side Blueprint that opens stock Molly's resource bank at unloading completion.
#include "MollyLandingAuthor.h"
#include "StockMolly.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/AssetRegistryState.h"
#include "EdGraphSchema_K2.h"
#include "Engine/Blueprint.h"
#include "HAL/FileManager.h"
#include "K2Node_CallFunction.h"
#include "K2Node_CustomEvent.h"
#include "K2Node_DynamicCast.h"
#include "K2Node_Event.h"
#include "K2Node_IfThenElse.h"
#include "K2Node_VariableGet.h"
#include "K2Node_VariableSet.h"
#include "Kismet/GameplayStatics.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "KismetCompiler.h"
#include "Misc/PackageName.h"
#include "Misc/Parse.h"
#include "Modules/ModuleManager.h"

IMPLEMENT_PRIMARY_GAME_MODULE(FDefaultGameModuleImpl, FSD, "FSD");

namespace
{
// DRG loads this owned Blueprint at mission startup.
constexpr TCHAR InitPath[] = TEXT("/Game/MollyReadyOnLanding/InitCave");
// Editor stubs reproduce stock object paths so the graph binds to the game's classes.
constexpr TCHAR PodBasePath[] = TEXT("/Game/LevelElements/Droppod/BP_DropPod_Base");
constexpr TCHAR LandingPodPath[] = TEXT("/Game/LevelElements/Droppod/BP_DropPod_Landing");
// Sample the completed handoff within 50 ms of the next server timer update.
constexpr TCHAR PollSeconds[] = TEXT("0.05");
// Allow slow starts and retire the watcher in missions without a Molly.
constexpr TCHAR WatchSeconds[] = TEXT("120.0");
// Retain the pod's Molly if the stock sequence clears its reference during handoff.
constexpr TCHAR StartupMolly[] = TEXT("StartupMolly");
// The engine timer calls this local event by name.
constexpr TCHAR PollEvent[] = TEXT("CheckMollyUnload");

// Allocate a node, keeping the generated graph inspectable in the editor.
template<class T>
T* Node(UEdGraph* Graph)
{
    auto* Result = NewObject<T>(Graph);
    Graph->AddNode(Result, false, false);
    Result->CreateNewGuid();
    Result->NodePosX = (Graph->Nodes.Num() % 5) * 420;
    Result->NodePosY = (Graph->Nodes.Num() / 5) * 230;
    return Result;
}

// Resolve a required UE4.27 K2 pin.
UEdGraphPin* Pin(UEdGraphNode* Item, const TCHAR* Name)
{
    auto* Result = Item->FindPin(FName(Name));
    checkf(Result, TEXT("Missing %s on %s"), Name, *Item->GetName());
    return Result;
}

// Connect through the standard K2 type checker.
void Wire(UEdGraphPin* From, UEdGraphNode* Target, const TCHAR* Name)
{
    checkf(GetDefault<UEdGraphSchema_K2>()->TryCreateConnection(From, Pin(Target, Name)),
        TEXT("Cannot connect %s to %s.%s"), *From->PinName.ToString(), *Target->GetName(), Name);
}

// Invoke an engine or stock Blueprint function.
UK2Node_CallFunction* Call(UEdGraph* Graph, UClass* Owner, const TCHAR* Name,
    UEdGraphPin* Exec = nullptr, UEdGraphPin* Target = nullptr)
{
    auto* Function = Owner->FindFunctionByName(FName(Name));
    checkf(Function, TEXT("Missing %s.%s"), *Owner->GetName(), Name);
    auto* Result = Node<UK2Node_CallFunction>(Graph);
    Result->SetFromFunction(Function);
    Result->AllocateDefaultPins();
    if (Exec) Wire(Exec, Result, TEXT("execute"));
    if (Target) Wire(Target, Result, TEXT("self"));
    return Result;
}

// Read a stock or initializer-owned reflected member.
UEdGraphPin* Read(UEdGraph* Graph, const TCHAR* Name, UClass* Owner = nullptr, UEdGraphPin* Target = nullptr)
{
    auto* Get = Node<UK2Node_VariableGet>(Graph);
    if (Owner) Get->VariableReference.SetExternalMember(FName(Name), Owner);
    else Get->VariableReference.SetSelfMember(FName(Name));
    Get->AllocateDefaultPins();
    if (Target) Wire(Target, Get, TEXT("self"));
    return Pin(Get, Name);
}

// Route execution based on a Blueprint condition.
UK2Node_IfThenElse* Branch(UEdGraph* Graph, UEdGraphPin* Exec, UEdGraphPin* Condition)
{
    auto* Result = Node<UK2Node_IfThenElse>(Graph);
    Result->AllocateDefaultPins();
    Wire(Exec, Result, TEXT("execute"));
    Wire(Condition, Result, TEXT("Condition"));
    return Result;
}

// Guard stock object access during level startup and teardown.
UEdGraphPin* Valid(UEdGraph* Graph, UEdGraphPin* Object)
{
    auto* Result = Call(Graph, UKismetSystemLibrary::StaticClass(), TEXT("IsValid"));
    Wire(Object, Result, TEXT("Object"));
    return Pin(Result, TEXT("ReturnValue"));
}

// Create a Blueprint in its runtime object namespace.
UBlueprint* MakeBlueprint(UClass* Parent, const TCHAR* Path)
{
    return FKismetEditorUtilities::CreateBlueprint(Parent, CreatePackage(Path),
        FName(*FPackageName::GetLongPackageAssetName(Path)), BPTYPE_Normal,
        UBlueprint::StaticClass(), UBlueprintGeneratedClass::StaticClass());
}

// Declare only fields consumed by the generated graph.
void Member(UBlueprint* Blueprint, const TCHAR* Name, FName Category, UClass* Class = nullptr)
{
    FEdGraphPinType Type;
    Type.PinCategory = Category;
    Type.PinSubCategoryObject = Class;
    check(FBlueprintEditorUtils::AddMemberVariable(Blueprint, FName(Name), Type));
}

// Compile Blueprint bytecode and save the authoring package for the cook.
bool Save(UBlueprint* Blueprint)
{
    FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(Blueprint);
    FCompilerResultsLog Log;
    FKismetEditorUtilities::CompileBlueprint(Blueprint, EBlueprintCompileOptions::None, &Log);
    if (Log.NumErrors != 0 || Blueprint->Status == BS_Error) return false;
    auto* Package = Blueprint->GetOutermost();
    FAssetRegistryModule::AssetCreated(Blueprint);
    const FString Path = FPackageName::LongPackageNameToFilename(Package->GetName(), FPackageName::GetAssetPackageExtension());
    return UPackage::SavePackage(Package, Blueprint, RF_Public | RF_Standalone, *Path);
}

// Watch the stock insertion pod only in a world with an authoritative GameMode.
UBlueprint* MakeInitializer(UClass* PodBase, UClass* LandingPod)
{
    auto* Blueprint = MakeBlueprint(AActor::StaticClass(), InitPath);
    Member(Blueprint, StartupMolly, UEdGraphSchema_K2::PC_Object, AMolly::StaticClass());
    FBlueprintEditorUtils::MarkBlueprintAsStructurallyModified(Blueprint);
    auto* Graph = Blueprint->UbergraphPages[0];

    auto* Begin = Node<UK2Node_Event>(Graph);
    Begin->EventReference.SetExternalMember(TEXT("ReceiveBeginPlay"), AActor::StaticClass());
    Begin->bOverrideFunction = true;
    Begin->AllocateDefaultPins();
    auto* GetMode = Call(Graph, UGameplayStatics::StaticClass(), TEXT("GetGameMode"));
    auto* Host = Branch(Graph, Pin(Begin, TEXT("then")), Valid(Graph, Pin(GetMode, TEXT("ReturnValue"))));
    Call(Graph, AActor::StaticClass(), TEXT("K2_DestroyActor"), Pin(Host, TEXT("else")));
    auto* Life = Call(Graph, AActor::StaticClass(), TEXT("SetLifeSpan"), Pin(Host, TEXT("then")));
    Pin(Life, TEXT("InLifespan"))->DefaultValue = WatchSeconds;
    auto* Timer = Call(Graph, UKismetSystemLibrary::StaticClass(), TEXT("K2_SetTimer"), Pin(Life, TEXT("then")));
    Pin(Timer, TEXT("FunctionName"))->DefaultValue = PollEvent;
    Pin(Timer, TEXT("Time"))->DefaultValue = PollSeconds;
    Pin(Timer, TEXT("bLooping"))->DefaultValue = TEXT("true");

    auto* Poll = Node<UK2Node_CustomEvent>(Graph);
    Poll->CustomFunctionName = FName(PollEvent);
    Poll->AllocateDefaultPins();
    auto* Find = Call(Graph, UGameplayStatics::StaticClass(), TEXT("GetActorOfClass"), Pin(Poll, TEXT("then")));
    GetDefault<UEdGraphSchema_K2>()->TrySetDefaultObject(*Pin(Find, TEXT("ActorClass")), LandingPod);
    auto* Pod = Pin(Find, TEXT("ReturnValue"));
    auto* PodFound = Branch(Graph, Pin(Find, TEXT("then")), Valid(Graph, Pod));

    auto* AsMolly = Node<UK2Node_DynamicCast>(Graph);
    AsMolly->TargetType = AMolly::StaticClass();
    AsMolly->SetPurity(true);
    AsMolly->AllocateDefaultPins();
    check(GetDefault<UEdGraphSchema_K2>()->TryCreateConnection(
        Read(Graph, TEXT("MuleInstance"), PodBase, Pod), AsMolly->GetCastSourcePin()));
    auto* Molly = AsMolly->GetCastResultPin();
    auto* HasMolly = Branch(Graph, Pin(PodFound, TEXT("then")), Valid(Graph, Molly));
    auto* Remember = Node<UK2Node_VariableSet>(Graph);
    Remember->VariableReference.SetSelfMember(FName(StartupMolly));
    Remember->AllocateDefaultPins();
    Wire(Molly, Remember, StartupMolly);
    Wire(Pin(HasMolly, TEXT("then")), Remember, TEXT("execute"));

    // Use the stock unload completion state instead of pod impact or a guessed delay.
    auto* Landed = Branch(Graph, Pin(Remember, TEXT("then")), Read(Graph, TEXT("MuleSequenceComplete"), PodBase, Pod));
    Wire(Pin(HasMolly, TEXT("else")), Landed, TEXT("execute"));
    auto* InitialMolly = Read(Graph, StartupMolly);
    auto* Ready = Branch(Graph, Pin(Landed, TEXT("then")), Valid(Graph, InitialMolly));
    auto* Open = Call(Graph, AMolly::StaticClass(), TEXT("SetOpenForDeposit"), Pin(Ready, TEXT("then")), InitialMolly);
    Pin(Open, TEXT("Open"))->DefaultValue = TEXT("true");
    auto* Flush = Call(Graph, AActor::StaticClass(), TEXT("ForceNetUpdate"), Pin(Open, TEXT("then")), InitialMolly);
    Call(Graph, AActor::StaticClass(), TEXT("K2_DestroyActor"), Pin(Flush, TEXT("then")));
    return Blueprint;
}

// Keep editor declarations out of the registry distributed with the Pak.
bool FilterRegistry(const FString& Input, const FString& Output)
{
    TUniquePtr<FArchive> Source(IFileManager::Get().CreateFileReader(*Input));
    FAssetRegistryState Registry;
    if (!Source || !Registry.Load(*Source))
    {
        UE_LOG(LogTemp, Error, TEXT("Could not read cooked registry %s"), *Input);
        return false;
    }
    FAssetRegistrySerializationOptions Options;
    Options.bSerializeAssetRegistry = true;
    Options.bSerializePackageData = true;
    const FName InitPackage(InitPath);
    Registry.PruneAssetData({InitPackage}, {}, Options);
    const int32 InitEntries = Registry.GetAssetsByPackageName(InitPackage).Num();
    if (InitEntries == 0 || InitEntries != Registry.GetNumAssets())
    {
        UE_LOG(LogTemp, Error, TEXT("Expected only %s in the filtered registry, got %d of %d rows"),
            InitPath, InitEntries, Registry.GetNumAssets());
        return false;
    }
    TUniquePtr<FArchive> Destination(IFileManager::Get().CreateFileWriter(*Output));
    UE_LOG(LogTemp, Display, TEXT("MOLLY_LANDING_REGISTRY %s (%d rows)"), InitPath, InitEntries);
    return Destination && Registry.Save(*Destination, Options);
}
}

// Declare stock signatures and author the standalone mission initializer.
int32 UMollyLandingAuthorCommandlet::Main(const FString& Params)
{
    FString Input;
    FString Output;
    if (FParse::Value(*Params, TEXT("RegistryInput="), Input) && FParse::Value(*Params, TEXT("RegistryOutput="), Output))
    {
        return FilterRegistry(Input, Output) ? 0 : 1;
    }

    auto* Base = MakeBlueprint(AActor::StaticClass(), PodBasePath);
    Member(Base, TEXT("MuleInstance"), UEdGraphSchema_K2::PC_Object, AMULE::StaticClass());
    Member(Base, TEXT("MuleSequenceComplete"), UEdGraphSchema_K2::PC_Boolean);
    if (!Save(Base)) return 1;
    auto* Landing = MakeBlueprint(Base->GeneratedClass, LandingPodPath);
    if (!Save(Landing) || !Save(MakeInitializer(Base->GeneratedClass, Landing->GeneratedClass))) return 1;

    UE_LOG(LogTemp, Display, TEXT("MOLLY_LANDING_GENERATED %s"), InitPath);
    return 0;
}
