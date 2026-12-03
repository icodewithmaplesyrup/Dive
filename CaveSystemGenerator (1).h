// CaveSystemGenerator.h
//
// Ported from a Godot 4.x GDScript (CaveSystemGenerator_v3.gd) to Unreal
// Engine C++. Procedurally grows a branching network of organic worm-tunnels
// and extrudes each into a tube mesh with collision, using
// UProceduralMeshComponent.
//
// REVISION NOTES (v2 of the port):
//   - NoiseFrequency restored to 0.15 (the noise is sampled in SEGMENT
//     steps, not centimeters, so the /100 rescale froze the steering).
//   - Vertical steering dampening now applies to Z (Unreal's up axis).
//   - Tube vertices are indexed and the UV seam is correct.
//   - UVs are world-scaled (UVTileSizeCm) so textures tile at a constant
//     real-world size instead of stretching over the whole tunnel.
//   - Generated components are Transient (not saved into the level), use
//     auto-generated unique names, and cook collision asynchronously.
//   - NEW: texture linking (BaseColor / Normal / ORM slots + parent material).
//   - NEW: wall decoration meshes (rocks, stalactites, etc.) scattered with
//     instancing, and an optional marker mesh at every tunnel exit.
//   - NEW: MaxTotalWalks safety cap on total tunnel count.
//
// KNOWN LIMITATION: every tunnel is its own tube. Nothing cuts an opening in
// a parent's wall where a branch leaves, or where tunnels cross. Fixing that
// needs a boolean/volumetric approach (Geometry Script, voxels, SDF).
//
// PORTING NOTES:
//
// 1. UNITS: Unreal's default world unit is 1 centimeter, while the original
//    Godot project was authored in meters. Distance defaults (SegmentLength,
//    MinRadius, MaxRadius, spawn spread, etc.) are already multiplied by 100.
//
// 2. NOISE: Godot's FastNoiseLite (simplex) has been replaced with
//    FMath::PerlinNoise3D. Same seed will NOT reproduce the Godot cave shape.
//
// 3. CLEANUP SAFETY: only components this actor generated are tracked in
//    GeneratedComponents and destroyed on regenerate.
//
// 4. MODULE DEPENDENCY: add "ProceduralMeshComponent" to your .Build.cs and
//    enable the Procedural Mesh Component plugin. Nothing else new is needed
//    (instanced meshes and dynamic materials live in "Engine").
//
// 5. MODULE NAME: DIVE1_API below must match your game module. Replace it
//    with <YOURPROJECT>_API if the module is named differently.
//
// 6. USAGE: place an instance in the level. It generates on BeginPlay, and
//    GenerateCaves() is also exposed as CallInEditor.
//
// 7. TEXTURES: assign a parent material with texture parameters named
//    "BaseColor", "Normal", "ORM" (names are configurable below), then drop
//    textures into the Texture slots. A dynamic material instance is made
//    for you on each generate.

#pragma once

#include "CoreMinimal.h"
#include "GameFramework/Actor.h"
#include "ProceduralMeshComponent.h"
#include "CaveSystemGenerator.generated.h"

class UStaticMesh;
class UTexture;
class UMaterialInterface;
class UMaterialInstanceDynamic;
class UHierarchicalInstancedStaticMeshComponent;

DECLARE_LOG_CATEGORY_EXTERN(LogCaveGen, Log, All);

/** One tunnel walk: an ordered list of centerline points and their radii. */
struct FTunnelPath
{
	TArray<FVector> Points;
	TArray<float> Radii;
};

/** A static mesh asset scattered across the cave walls. */
USTRUCT(BlueprintType)
struct FCaveDecorEntry
{
	GENERATED_BODY()

	/** The model to scatter (drag any imported static mesh here). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Decor")
	TObjectPtr<UStaticMesh> Mesh = nullptr;

	/** Optional. Leave empty to use the material baked into the mesh. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Decor")
	TObjectPtr<UMaterialInterface> MaterialOverride = nullptr;

	/** Average number of instances per tunnel segment (fractions allowed). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Decor", meta = (ClampMin = "0.0", ClampMax = "20.0"))
	float InstancesPerSegment = 0.5f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Decor", meta = (ClampMin = "0.01"))
	float MinScale = 0.8f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Decor", meta = (ClampMin = "0.01"))
	float MaxScale = 1.5f;

	/** How far (cm) the instance is pushed into the wall so it doesn't float. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Decor")
	float EmbedDepthCm = 10.0f;

	/** Mesh +Z axis points out of the wall into the tunnel. Off = always upright. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Decor")
	bool bAlignToWall = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Decor")
	bool bGenerateCollision = false;
};

UCLASS()
class DIVE1_API ACaveSystemGenerator : public AActor
{
	GENERATED_BODY()

public:
	ACaveSystemGenerator();

	/** Clears and regenerates the full cave network. Also runs on BeginPlay. */
	UFUNCTION(CallInEditor, BlueprintCallable, Category = "Cave Generation")
	void GenerateCaves();

	/** End of every leaf tunnel - candidates for level exits / chamber placement. */
	UFUNCTION(BlueprintPure, Category = "Cave Generation")
	const TArray<FVector>& GetExitPoints() const { return ExitPoints; }

protected:
	virtual void BeginPlay() override;

public:
	// ---------------- Generation Settings ----------------

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Generation Settings")
	bool bUseRandomSeed = true;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Generation Settings")
	int32 RandomSeed = 0;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Generation Settings")
	int32 NumPrimaryTunnels = 3;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Generation Settings")
	int32 MinSegments = 40;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Generation Settings")
	int32 MaxSegments = 70;

	/** In cm. Godot default was 3.0 (meters); this is that x100. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Generation Settings")
	float SegmentLength = 300.0f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Generation Settings", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float TurnNoiseStrength = 0.6f;

	/** In cm. Godot default was 1.5 (meters); this is that x100. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Generation Settings")
	float MinRadius = 150.0f;

	/** In cm. Godot default was 3.0 (meters); this is that x100. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Generation Settings")
	float MaxRadius = 300.0f;

	/**
	 * Frequency multiplier on the noise input. The input is measured in
	 * segment steps (not centimeters), so this stays at the Godot value of
	 * 0.15 regardless of unit scale. Higher = windier tunnels.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Generation Settings")
	float NoiseFrequency = 0.15f;

	/** Safety cap on total tunnels (primary + branches) per generate. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Generation Settings", meta = (ClampMin = "1"))
	int32 MaxTotalWalks = 64;

	// ---------------- Chambers ----------------

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Chambers", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float ChamberChance = 0.04f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Chambers")
	float ChamberRadiusMultiplier = 2.5f;

	/** How many neighboring points blend toward the chamber size. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Chambers")
	int32 ChamberFalloffSegments = 3;

	// ---------------- Branching ----------------

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Branching", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float BranchChancePerSegment = 0.02f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Branching")
	int32 MaxBranchesPerTree = 6;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Branching", meta = (ClampMin = "0.0", ClampMax = "1.0"))
	float BranchMinParentProgress = 0.2f;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Branching")
	int32 MaxBranchDepth = 3;

	// ---------------- Mesh ----------------

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mesh")
	int32 RingSides = 10;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Mesh")
	bool bGenerateCollision = true;

	// ---------------- Appearance (Material / Textures) ----------------

	/**
	 * Parent material for the tunnel walls. If any texture slot below is
	 * filled, a dynamic instance of this material is created and the
	 * textures are pushed into the parameters named below. With no textures
	 * assigned, this material is used as-is.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Appearance")
	TObjectPtr<UMaterialInterface> TunnelMaterial = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Appearance")
	TObjectPtr<UTexture> BaseColorTexture = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Appearance")
	TObjectPtr<UTexture> NormalTexture = nullptr;

	/** Packed Occlusion (R) / Roughness (G) / Metallic (B). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Appearance")
	TObjectPtr<UTexture> ORMTexture = nullptr;

	/** Texture parameter names in the parent material. Change if yours differ. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Appearance")
	FName BaseColorParamName = TEXT("BaseColor");

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Appearance")
	FName NormalParamName = TEXT("Normal");

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Appearance")
	FName ORMParamName = TEXT("ORM");

	/**
	 * Real-world size (cm) that one full texture repeat covers on the walls.
	 * UVs are generated from this, so textures keep a constant scale however
	 * long or wide a tunnel is. Around the circumference the repeat count is
	 * rounded to a whole number so the seam stays clean.
	 */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Appearance", meta = (ClampMin = "10.0"))
	float UVTileSizeCm = 400.0f;

	// ---------------- Decor (Models) ----------------

	/** Static meshes scattered across the walls (rocks, stalactites, crystals...). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Decor")
	TArray<FCaveDecorEntry> DecorMeshes;

	/** Optional model placed at the end of every tunnel (exit door, shrine, loot...). */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Decor")
	TObjectPtr<UStaticMesh> ExitMarkerMesh = nullptr;

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Decor")
	FVector ExitMarkerScale = FVector(1.0f, 1.0f, 1.0f);

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Decor")
	bool bExitMarkerCollision = false;

	// ---------------- Debug ----------------

	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Debug")
	bool bDebugLogging = true;

	/** Draws a debug sphere at every path point. Expensive - one-off inspection only. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Debug")
	bool bDebugDrawPathPoints = false;

	/** Moves the first ACameraActor found in the level to frame the generated geometry. */
	UPROPERTY(EditAnywhere, BlueprintReadWrite, Category = "Debug")
	bool bDebugAutofitCamera = false;

private:
	void ClearGeneratedComponents();

	void GrowTunnel(const FVector& StartPos, const FVector& StartDir, int32 SegmentCount, int32 BranchesLeft, int32 Depth, int32 WalkIndex);

	void BlendChamberIntoNeighbors(FTunnelPath& Path, float ChamberRadius);

	/** Builds the dynamic material (if textures are set) and returns what meshes should use. */
	UMaterialInterface* PrepareTunnelMaterial();

	void BuildAllMeshes();

	void BuildTunnelMesh(const FTunnelPath& Path, int32 PathIndex, UMaterialInterface* Material);

	/** Parallel-transport frames for every point on a path. */
	void ComputeRingFrames(const FTunnelPath& Path, TArray<FVector>& OutTangents, TArray<FVector>& OutRights, TArray<FVector>& OutUps) const;

	void BuildDecor();

	void BuildExitMarkers();

	UHierarchicalInstancedStaticMeshComponent* CreateInstancedComponent(UStaticMesh* Mesh, UMaterialInterface* MaterialOverride, bool bCollision, const TArray<FTransform>& Transforms);

	void DebugDrawPathPoints();

	void DebugAutofitCamera();

	void DebugLog(const FString& Message) const;

	float SampleNoise(float X, float Y, float Z) const;

	FRandomStream Rng;

	TArray<FTunnelPath> Paths;

	/** End of every leaf tunnel - see GetExitPoints(). */
	TArray<FVector> ExitPoints;

	/** Travel direction at each exit point (parallel to ExitPoints). */
	TArray<FVector> ExitDirs;

	int32 WalksStarted = 0;

	/** Everything this actor has generated (tube meshes + instanced decor),
	 *  tracked so cleanup only ever destroys components we created. */
	UPROPERTY(Transient)
	TArray<TObjectPtr<UPrimitiveComponent>> GeneratedComponents;

	/** Keeps the runtime material alive (and out of the garbage collector). */
	UPROPERTY(Transient)
	TObjectPtr<UMaterialInstanceDynamic> DynamicTunnelMaterial = nullptr;

	UPROPERTY()
	TObjectPtr<USceneComponent> CaveRoot = nullptr;
};
