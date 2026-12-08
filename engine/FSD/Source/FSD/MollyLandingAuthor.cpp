// Cook a host-side Blueprint that opens stock Molly's resource bank and trays at the unloading target.
#include "MollyLandingAuthor.h"
#include "StockMolly.h"

#include "AssetRegistry/AssetRegistryModule.h"
#include "AssetRegistry/AssetRegistryState.h"
#include "Components/SceneComponent.h"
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
#include "Kismet/KismetMathLibrary.h"
#include "Kismet/KismetSystemLibrary.h"
#include "Kismet2/BlueprintEditorUtils.h"
#include "Kismet2/KismetEditorUtilities.h"
#include "KismetCompiler.h"
#include "Misc/PackageName.h"
#include "Misc/Parse.h"
#include "Modules/ModuleManager.h"
#include "Net/NetPushModelHelpers.h"

IMPLEMENT_PRIMARY_GAME_MODULE(FDefaultGameModuleImpl, FSD, "FSD");

namespace
{
// DRG loads this owned Blueprint at mission startup.
constexpr TCHAR InitPath[] = TEXT("/Game/MollyReadyOnLanding/InitCave");
// Editor stubs reproduce stock object paths so the graph binds to the game's classes.
constexpr TCHAR PodBasePath[] = TEXT("/Game/LevelElements/Droppod/BP_DropPod_Base");
constexpr TCHAR LandingPodPath[] = TEXT("/Game/LevelElements/Droppod/BP_DropPod_Landing");
constexpr TCHAR DonkeyPath[] = TEXT("/Game/GameElements/Donkey/BP_Donkey");
// The stock robot owns the replicated tray state and its animation callback.
constexpr TCHAR TrayState[] = TEXT("IsTrayOpen");
constexpr TCHAR TrayNotify[] = TEXT("OnRep_IsTrayOpen");
// Sample Molly's position and the stock handoff state every 50 ms.
constexpr TCHAR PollSeconds[] = TEXT("0.05");
// Accept residual interpolation under two Unreal units (centimeters) at the stock target.
constexpr TCHAR LandingToleranceCm[] = TEXT("2.0");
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
void Member(UBlueprint* Blueprint, const TCHAR* Name, FName Category, UObject* Subtype = nullptr)
{
    FEdGraphPinType Type;
    Type.PinCategory = Category;
    Type.PinSubCategoryObject = Subtype;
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

// Read the translation from stock or component transform pins.
UEdGraphPin* Location(UEdGraph* Graph, UEdGraphPin* Transform)
{
    auto* Break = Call(Graph, UKismetMathLibrary::StaticClass(), TEXT("BreakTransform"));
    Wire(Transform, Break, TEXT("InTransform"));
    return Pin(Break, TEXT("Location"));
}

// Compare the robot's origin against the stock target in the same space.
UEdGraphPin* AtLocation(UEdGraph* Graph, UEdGraphPin* Actual, UEdGraphPin* Target)
{
    auto* Distance = Call(Graph, UKismetMathLibrary::StaticClass(), TEXT("Vector_Distance"));
    Wire(Actual, Distance, TEXT("V1"));
    Wire(Target, Distance, TEXT("V2"));
    auto* Close = Call(Graph, UKismetMathLibrary::StaticClass(), TEXT("LessEqual_FloatFloat"));
    Wire(Pin(Distance, TEXT("ReturnValue")), Close, TEXT("A"));
    Pin(Close, TEXT("B"))->DefaultValue = LandingToleranceCm;
    return Pin(Close, TEXT("ReturnValue"));
}

// Use the stock gate and request prompt replication to unmodified clients.
UEdGraphPin* OpenDeposit(UEdGraph* Graph, UEdGraphPin* Exec, UEdGraphPin* Molly)
{
    auto* Open = Call(Graph, AMolly::StaticClass(), TEXT("SetOpenForDeposit"), Exec, Molly);
    Pin(Open, TEXT("Open"))->DefaultValue = TEXT("true");
    return Pin(Call(Graph, AActor::StaticClass(), TEXT("ForceNetUpdate"), Pin(Open, TEXT("then")), Molly), TEXT("then"));
}

// Open the stock trays once per state change and reuse the game's animation callback.
void OpenTrays(UEdGraph* Graph, UEdGraphPin* Exec, UClass* DonkeyClass, UEdGraphPin* Molly)
{
    auto* AsDonkey = Node<UK2Node_DynamicCast>(Graph);
    AsDonkey->TargetType = DonkeyClass;
    AsDonkey->SetPurity(false);
    AsDonkey->AllocateDefaultPins();
    Wire(Exec, AsDonkey, TEXT("execute"));
    check(GetDefault<UEdGraphSchema_K2>()->TryCreateConnection(Molly, AsDonkey->GetCastSourcePin()));
    auto* Donkey = AsDonkey->GetCastResultPin();
    auto* AlreadyOpen = Branch(Graph, AsDonkey->GetValidCastPin(), Read(Graph, TrayState, DonkeyClass, Donkey));
    auto* SetTray = Node<UK2Node_VariableSet>(Graph);
    SetTray->VariableReference.SetExternalMember(FName(TrayState), DonkeyClass);
    SetTray->AllocateDefaultPins();
    Wire(Pin(AlreadyOpen, TEXT("else")), SetTray, TEXT("execute"));
    Wire(Donkey, SetTray, TEXT("self"));
    Pin(SetTray, TrayState)->DefaultValue = TEXT("true");

    // Resolve the actual game's replication index by name instead of baking the editor stub's index.
    auto* Notify = Call(Graph, DonkeyClass, TrayNotify, Pin(SetTray, TEXT("then")), Donkey);
    auto* Dirty = Call(Graph, UNetPushModelHelpers::StaticClass(), TEXT("MarkPropertyDirty"), Pin(Notify, TEXT("then")));
    Wire(Donkey, Dirty, TEXT("Object"));
    Pin(Dirty, TEXT("PropertyName"))->DefaultValue = TrayState;
    Call(Graph, AActor::StaticClass(), TEXT("ForceNetUpdate"), Pin(Dirty, TEXT("then")), Donkey);
}

// Open at the unload target even if the bay's remaining animation is still playing.
void OpenAtTouchdown(UEdGraph* Graph, UEdGraphPin* Exec, UClass* PodBase, UEdGraphPin* Pod, UClass* DonkeyClass,
    UEdGraphPin* Molly)
{
    auto* Target = Location(Graph, Read(Graph, TEXT("MuleUnloadTransform"), PodBase, Pod));
    auto* Missing = Call(Graph, UKismetMathLibrary::StaticClass(), TEXT("Vector_IsNearlyZero"));
    Wire(Target, Missing, TEXT("A"));
    // The uninitialized stock unload transform has zero translation.
    auto* HasTarget = Branch(Graph, Exec, Pin(Missing, TEXT("ReturnValue")));
    auto* Root = Pin(Call(Graph, AActor::StaticClass(), TEXT("K2_GetRootComponent"), nullptr, Molly), TEXT("ReturnValue"));
    auto* HasRoot = Branch(Graph, Pin(HasTarget, TEXT("else")), Valid(Graph, Root));

    // The unload animation writes a relative transform, which is world-space after detach.
    auto* Relative = Call(Graph, USceneComponent::StaticClass(), TEXT("GetRelativeTransform"), nullptr, Root);
    auto* RelativeMatch = AtLocation(Graph, Location(Graph, Pin(Relative, TEXT("ReturnValue"))), Target);

    // After detach, compare the same target in pod space against Molly's world position.
    auto* PodWorld = Call(Graph, AActor::StaticClass(), TEXT("GetTransform"), nullptr, Pod);
    auto* WorldTarget = Call(Graph, UKismetMathLibrary::StaticClass(), TEXT("TransformLocation"));
    Wire(Pin(PodWorld, TEXT("ReturnValue")), WorldTarget, TEXT("T"));
    Wire(Target, WorldTarget, TEXT("Location"));
    auto* WorldPosition = Call(Graph, AActor::StaticClass(), TEXT("K2_GetActorLocation"), nullptr, Molly);
    auto* Arrived = Call(Graph, UKismetMathLibrary::StaticClass(), TEXT("BooleanOR"));
    Wire(RelativeMatch, Arrived, TEXT("A"));
    Wire(AtLocation(Graph, Pin(WorldPosition, TEXT("ReturnValue")), Pin(WorldTarget, TEXT("ReturnValue"))), Arrived, TEXT("B"));
    auto* Touchdown = Branch(Graph, Pin(HasRoot, TEXT("then")), Pin(Arrived, TEXT("ReturnValue")));

    // Stock may reapply its closed state until handoff. Write again only while the bank is closed at the target.
    auto* Bank = Read(Graph, TEXT("ResourceBank"), AMolly::StaticClass(), Molly);
    auto* HasBank = Branch(Graph, Pin(Touchdown, TEXT("then")), Valid(Graph, Bank));
    auto* BankOpen = Branch(Graph, Pin(HasBank, TEXT("then")), Read(Graph, TEXT("OpenForDeposit"), UResourceBank::StaticClass(), Bank));
    auto* UpdatedBank = OpenDeposit(Graph, Pin(BankOpen, TEXT("else")), Molly);

    // Re-read the gate after a write so the animation only signals an available interaction.
    auto* Confirmed = Branch(Graph, Pin(BankOpen, TEXT("then")), Read(Graph, TEXT("OpenForDeposit"), UResourceBank::StaticClass(), Bank));
    Wire(UpdatedBank, Confirmed, TEXT("execute"));
    OpenTrays(Graph, Pin(Confirmed, TEXT("then")), DonkeyClass, Molly);
}

// Watch the stock insertion pod only in a world with an authoritative GameMode.
UBlueprint* MakeInitializer(UClass* PodBase, UClass* LandingPod, UClass* DonkeyClass)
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

    auto* InitialMolly = Read(Graph, StartupMolly);
    auto* Ready = Branch(Graph, Pin(Remember, TEXT("then")), Valid(Graph, InitialMolly));
    Wire(Pin(HasMolly, TEXT("else")), Ready, TEXT("execute"));
    auto* Complete = Branch(Graph, Pin(Ready, TEXT("then")), Read(Graph, TEXT("MuleSequenceComplete"), PodBase, Pod));
    OpenAtTouchdown(Graph, Pin(Complete, TEXT("else")), PodBase, Pod, DonkeyClass, InitialMolly);

    // Preserve the post-unload path when the target was unavailable, then retire the watcher.
    auto* Done = OpenDeposit(Graph, Pin(Complete, TEXT("then")), InitialMolly);
    Call(Graph, AActor::StaticClass(), TEXT("K2_DestroyActor"), Done);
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
    Member(Base, TEXT("MuleUnloadTransform"), UEdGraphSchema_K2::PC_Struct, TBaseStructure<FTransform>::Get());
    Member(Base, TEXT("MuleSequenceComplete"), UEdGraphSchema_K2::PC_Boolean);
    if (!Save(Base)) return 1;
    auto* Landing = MakeBlueprint(Base->GeneratedClass, LandingPodPath);
    if (!Save(Landing)) return 1;

    auto* Donkey = MakeBlueprint(AMolly::StaticClass(), DonkeyPath);
    // Keep the editor field unreplicated so K2 does not bake a replication index from the stub.
    Member(Donkey, TrayState, UEdGraphSchema_K2::PC_Boolean);
    auto* Notify = FBlueprintEditorUtils::CreateNewGraph(Donkey, FName(TrayNotify), UEdGraph::StaticClass(),
        UEdGraphSchema_K2::StaticClass());
    FBlueprintEditorUtils::AddFunctionGraph(Donkey, Notify, true, static_cast<UClass*>(nullptr));
    if (!Save(Donkey) || !Save(MakeInitializer(Base->GeneratedClass, Landing->GeneratedClass, Donkey->GeneratedClass))) return 1;

    UE_LOG(LogTemp, Display, TEXT("MOLLY_LANDING_GENERATED %s"), InitPath);
    return 0;
}
