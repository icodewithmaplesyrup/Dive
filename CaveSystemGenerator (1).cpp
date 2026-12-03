// CaveSystemGenerator.cpp
//
// See CaveSystemGenerator.h for revision and porting notes.

#include "CaveSystemGenerator.h"
#include "Camera/CameraActor.h"
#include "Kismet/GameplayStatics.h"
#include "DrawDebugHelpers.h"
#include "Components/HierarchicalInstancedStaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/Texture.h"
#include "Materials/MaterialInstanceDynamic.h"

DEFINE_LOG_CATEGORY(LogCaveGen);

ACaveSystemGenerator::ACaveSystemGenerator()
{
	PrimaryActorTick.bCanEverTick = false;

	CaveRoot = CreateDefaultSubobject<USceneComponent>(TEXT("CaveRoot"));
	RootComponent = CaveRoot;
}

void ACaveSystemGenerator::BeginPlay()
{
	Super::BeginPlay();
	GenerateCaves();
}

void ACaveSystemGenerator::GenerateCaves()
{
	const double StartTime = FPlatformTime::Seconds();

	const int32 SeedToUse = bUseRandomSeed ? FMath::Rand() : RandomSeed;
	Rng.Initialize(SeedToUse);

	DebugLog(FString::Printf(TEXT("=== GenerateCaves() start (seed: %d) ==="), SeedToUse));

	Paths.Empty();
	ExitPoints.Empty();
	ExitDirs.Empty();
	WalksStarted = 0;
	ClearGeneratedComponents();

	for (int32 I = 0; I < NumPrimaryTunnels; ++I)
	{
		FVector StartPos = FVector::ZeroVector;
		if (I > 0)
		{
			// X/Y = horizontal spread, Z = vertical spread (cm).
			StartPos = FVector(
				Rng.FRandRange(-600.0f, 600.0f),
				Rng.FRandRange(-600.0f, 600.0f),
				Rng.FRandRange(-300.0f, 100.0f));
		}

		// Keep tunnels roughly horizontal-biased; tweak the Z range for verticality.
		const FVector StartDir = FVector(
			Rng.FRandRange(-1.0f, 1.0f),
			Rng.FRandRange(-1.0f, 1.0f),
			Rng.FRandRange(-0.25f, 0.25f)).GetSafeNormal();

		DebugLog(FString::Printf(TEXT("Starting primary tunnel %d at %s, dir %s"), I, *StartPos.ToString(), *StartDir.ToString()));
		GrowTunnel(StartPos, StartDir, Rng.RandRange(MinSegments, MaxSegments), MaxBranchesPerTree, 0, I);
	}

	DebugLog(FString::Printf(TEXT("Walk phase complete: %d total paths, %d exit points"), Paths.Num(), ExitPoints.Num()));
	for (int32 I = 0; I < Paths.Num(); ++I)
	{
		const FTunnelPath& P = Paths[I];
		if (P.Points.Num() == 0)
		{
			DebugLog(FString::Printf(TEXT("  [WARNING] path %d has zero points"), I));
		}
		else
		{
			DebugLog(FString::Printf(TEXT("  path %d: %d points, starts %s, ends %s"),
				I, P.Points.Num(), *P.Points[0].ToString(), *P.Points.Last().ToString()));
		}
	}

	BuildAllMeshes();
	BuildDecor();
	BuildExitMarkers();

	if (bDebugDrawPathPoints)
	{
		DebugDrawPathPoints();
	}

	if (bDebugAutofitCamera)
	{
		DebugAutofitCamera();
	}

	const double ElapsedMs = (FPlatformTime::Seconds() - StartTime) * 1000.0;
	DebugLog(FString::Printf(TEXT("=== GenerateCaves() complete in %.1f ms ==="), ElapsedMs));
}

// Only destroys components THIS actor generated (tracked directly in
// GeneratedComponents), so anything else attached to the actor - a camera,
// a light, hand-placed geometry - is never touched.
void ACaveSystemGenerator::ClearGeneratedComponents()
{
	int32 Removed = 0;
	for (UPrimitiveComponent* Comp : GeneratedComponents)
	{
		if (IsValid(Comp))
		{
			Comp->DestroyComponent();
			++Removed;
		}
	}
	GeneratedComponents.Empty();
	DynamicTunnelMaterial = nullptr;

	// Debug path-point spheres use the engine's global persistent debug-line
	// system, so clear those here too. Note this flushes ALL persistent debug
	// lines in the world, not just this actor's.
	if (UWorld* World = GetWorld())
	{
		FlushPersistentDebugLines(World);
	}

	if (Removed > 0)
	{
		DebugLog(FString::Printf(TEXT("Cleared %d previously generated components"), Removed));
	}
}

// Recursively walks a tunnel path, occasionally spawning branch tunnels.
// BranchesLeft is intentionally passed by value (matching the original
// GDScript's semantics): it decrements across sibling branch spawns within
// one call's segment loop, but a child subtree's own decrements never
// propagate back up to the parent. MaxTotalWalks is the hard global cap.
void ACaveSystemGenerator::GrowTunnel(const FVector& StartPos, const FVector& StartDir, int32 SegmentCount, int32 BranchesLeft, int32 Depth, int32 WalkIndex)
{
	if (Depth > MaxBranchDepth)
	{
		return;
	}
	if (WalksStarted >= MaxTotalWalks)
	{
		DebugLog(TEXT("[WARNING] MaxTotalWalks reached - skipping a tunnel."));
		return;
	}
	++WalksStarted;

	FTunnelPath Path;
	FVector Pos = StartPos;
	FVector Dir = StartDir.GetSafeNormal();
	Path.Points.Add(Pos);
	Path.Radii.Add(Rng.FRandRange(MinRadius, MaxRadius));

	// Unique noise offset per walk so parallel tunnels don't curve identically.
	const FVector NoiseOffset(
		Rng.FRandRange(0.0f, 10000.0f),
		Rng.FRandRange(0.0f, 10000.0f),
		Rng.FRandRange(0.0f, 10000.0f));

	int32 BranchesSpawned = 0;

	for (int32 S = 0; S < SegmentCount; ++S)
	{
		const float T = static_cast<float>(S) * 0.12f;
		// Unreal is Z-up, so Z is the vertical axis that gets dampened.
		FVector Turn(
			SampleNoise(NoiseOffset.X + T, 0.0f, 0.0f),
			SampleNoise(0.0f, NoiseOffset.Y + T, 0.0f),
			SampleNoise(0.0f, 0.0f, NoiseOffset.Z + T) * 0.5f);
		Turn *= TurnNoiseStrength;

		Dir = (Dir + Turn * 0.3f).GetSafeNormal();
		Pos += Dir * SegmentLength;

		float Radius = Rng.FRandRange(MinRadius, MaxRadius);
		if (Rng.FRand() < ChamberChance)
		{
			Radius *= ChamberRadiusMultiplier;
			BlendChamberIntoNeighbors(Path, Radius);
		}

		Path.Points.Add(Pos);
		Path.Radii.Add(Radius);

		// Chance to spawn a branch tunnel from this point.
		if (BranchesLeft > 0 && S > SegmentCount * BranchMinParentProgress && Rng.FRand() < BranchChancePerSegment)
		{
			--BranchesLeft;
			++BranchesSpawned;

			const float YawAngle = Rng.FRandRange(-PI * 0.6f, PI * 0.6f);
			FVector BranchDir = FQuat(FVector::UpVector, YawAngle).RotateVector(Dir);

			FVector SideAxis = FVector::CrossProduct(Dir, FVector::UpVector);
			if (SideAxis.Size() > 0.001f)
			{
				SideAxis.Normalize();
				const float PitchAngle = Rng.FRandRange(-0.4f, 0.4f);
				BranchDir = FQuat(SideAxis, PitchAngle).RotateVector(BranchDir);
			}

			GrowTunnel(Pos, BranchDir, static_cast<int32>(SegmentCount * 0.6f), BranchesLeft, Depth + 1, WalkIndex);
		}
	}

	if (BranchesSpawned > 0)
	{
		DebugLog(FString::Printf(TEXT("  walk %d (depth %d) spawned %d branches"), WalkIndex, Depth, BranchesSpawned));
	}

	ExitPoints.Add(Pos);
	ExitDirs.Add(Dir);
	Paths.Add(Path);
}

// Softens a sudden chamber radius spike into the last few points so the
// transition reads as a widening cavern instead of a jarring balloon.
void ACaveSystemGenerator::BlendChamberIntoNeighbors(FTunnelPath& Path, float ChamberRadius)
{
	const int32 Count = Path.Radii.Num();
	const int32 LoopCount = FMath::Min(ChamberFalloffSegments, Count);
	for (int32 I = 0; I < LoopCount; ++I)
	{
		const int32 Idx = Count - 1 - I;
		const float Blend = 1.0f - (static_cast<float>(I) / ChamberFalloffSegments);
		Path.Radii[Idx] = FMath::Lerp(Path.Radii[Idx], ChamberRadius, Blend * 0.5f);
	}
}

// Returns the material every tunnel mesh should use. If textures are
// assigned, wraps TunnelMaterial in a dynamic instance and pushes them into
// the named parameters. This is what makes "drop a texture in the slot" work
// with no manual material editing per generate.
UMaterialInterface* ACaveSystemGenerator::PrepareTunnelMaterial()
{
	DynamicTunnelMaterial = nullptr;

	const bool bHasTextures = BaseColorTexture || NormalTexture || ORMTexture;

	if (!TunnelMaterial)
	{
		if (bHasTextures)
		{
			DebugLog(TEXT("[WARNING] Textures are assigned but TunnelMaterial is empty. ")
				TEXT("Assign a parent material with texture parameters (see BaseColorParamName etc.)."));
		}
		return nullptr;
	}

	if (!bHasTextures)
	{
		return TunnelMaterial;
	}

	DynamicTunnelMaterial = UMaterialInstanceDynamic::Create(TunnelMaterial, this);
	if (!DynamicTunnelMaterial)
	{
		DebugLog(TEXT("[WARNING] Failed to create dynamic material instance."));
		return TunnelMaterial;
	}

	if (BaseColorTexture)
	{
		DynamicTunnelMaterial->SetTextureParameterValue(BaseColorParamName, BaseColorTexture);
	}
	if (NormalTexture)
	{
		DynamicTunnelMaterial->SetTextureParameterValue(NormalParamName, NormalTexture);
	}
	if (ORMTexture)
	{
		DynamicTunnelMaterial->SetTextureParameterValue(ORMParamName, ORMTexture);
	}

	DebugLog(TEXT("Created dynamic tunnel material with assigned textures"));
	return DynamicTunnelMaterial;
}

void ACaveSystemGenerator::BuildAllMeshes()
{
	UMaterialInterface* Material = PrepareTunnelMaterial();

	int32 Built = 0;
	int32 Skipped = 0;
	for (int32 I = 0; I < Paths.Num(); ++I)
	{
		if (Paths[I].Points.Num() < 2)
		{
			++Skipped;
			continue;
		}
		BuildTunnelMesh(Paths[I], I, Material);
		++Built;
	}
	DebugLog(FString::Printf(TEXT("Mesh phase complete: %d meshes built, %d paths skipped (too few points)"), Built, Skipped));
}

// Computes a parallel-transport frame (carries the "up" vector forward from
// point to point) so tubes and anything placed on their walls don't twist.
void ACaveSystemGenerator::ComputeRingFrames(const FTunnelPath& Path, TArray<FVector>& OutTangents, TArray<FVector>& OutRights, TArray<FVector>& OutUps) const
{
	const int32 Count = Path.Points.Num();
	OutTangents.Reset(Count);
	OutRights.Reset(Count);
	OutUps.Reset(Count);

	FVector Up = FVector::UpVector;

	for (int32 I = 0; I < Count; ++I)
	{
		const FVector& Pos = Path.Points[I];
		FVector Tangent;
		if (I == 0)
		{
			Tangent = (Path.Points[I + 1] - Pos).GetSafeNormal();
		}
		else if (I == Count - 1)
		{
			Tangent = (Pos - Path.Points[I - 1]).GetSafeNormal();
		}
		else
		{
			Tangent = (Path.Points[I + 1] - Path.Points[I - 1]).GetSafeNormal();
		}

		FVector ReferenceUp = Up;
		if (FMath::Abs(FVector::DotProduct(Tangent, ReferenceUp)) > 0.99f)
		{
			ReferenceUp = FVector::RightVector;
		}
		const FVector Right = FVector::CrossProduct(Tangent, ReferenceUp).GetSafeNormal();
		const FVector NewUp = FVector::CrossProduct(Right, Tangent).GetSafeNormal();
		Up = NewUp; // carried forward - this is the parallel-transport step

		OutTangents.Add(Tangent);
		OutRights.Add(Right);
		OutUps.Add(NewUp);
	}
}

// Extrudes a path into an indexed tube mesh. Per-vertex normals point from
// the wall back toward the centerline (players are inside the tunnel). The
// triangle winding was checked against Unreal's convention (front face =
// clockwise, i.e. (v1-v0)x(v2-v0) points toward the viewer) and faces
// inward. If it still looks inside-out in your project, negate Normal below
// and swap the last two indices of each triangle.
//
// UVs: U runs around the circumference with a whole number of texture
// repeats (so the seam is clean), V runs along the tunnel in real distance
// divided by UVTileSizeCm so texture scale is constant. Each ring has
// RingSides + 1 vertices; the last duplicates the first so U can reach its
// full value without smearing the final quad.
void ACaveSystemGenerator::BuildTunnelMesh(const FTunnelPath& Path, int32 PathIndex, UMaterialInterface* Material)
{
	const int32 NumRings = Path.Points.Num();
	if (NumRings < 2 || RingSides < 3)
	{
		return;
	}

	TArray<FVector> Tangents, Rights, Ups;
	ComputeRingFrames(Path, Tangents, Rights, Ups);

	const float TileSize = FMath::Max(UVTileSizeCm, 1.0f);

	float RadiusSum = 0.0f;
	for (float R : Path.Radii)
	{
		RadiusSum += R;
	}
	const float AvgRadius = RadiusSum / FMath::Max(1, Path.Radii.Num());
	const int32 UTiles = FMath::Max(1, FMath::RoundToInt((2.0f * PI * AvgRadius) / TileSize));

	const int32 Cols = RingSides + 1;

	TArray<FVector> Vertices;
	TArray<int32> Triangles;
	TArray<FVector> Normals;
	TArray<FVector2D> UVs;
	TArray<FProcMeshTangent> MeshTangents;
	TArray<FLinearColor> VertexColors;

	Vertices.Reserve(NumRings * Cols);
	Normals.Reserve(NumRings * Cols);
	UVs.Reserve(NumRings * Cols);
	MeshTangents.Reserve(NumRings * Cols);
	Triangles.Reserve((NumRings - 1) * RingSides * 6);

	float Distance = 0.0f;
	for (int32 I = 0; I < NumRings; ++I)
	{
		if (I > 0)
		{
			Distance += (Path.Points[I] - Path.Points[I - 1]).Size();
		}
		const float V = Distance / TileSize;

		for (int32 S = 0; S < Cols; ++S)
		{
			const float Fraction = static_cast<float>(S) / RingSides;
			const float Angle = Fraction * (2.0f * PI); // S == RingSides lands back on S == 0
			const FVector Radial = Rights[I] * FMath::Cos(Angle) + Ups[I] * FMath::Sin(Angle);

			Vertices.Add(Path.Points[I] + Radial * Path.Radii[I]);

			const FVector Normal = -Radial; // wall -> centerline
			Normals.Add(Normal);
			UVs.Add(FVector2D(Fraction * UTiles, V));
			MeshTangents.Add(FProcMeshTangent(FVector::CrossProduct(Normal, Tangents[I]).GetSafeNormal(), false));
		}
	}

	for (int32 I = 0; I < NumRings - 1; ++I)
	{
		for (int32 S = 0; S < RingSides; ++S)
		{
			const int32 A0 = I * Cols + S;
			const int32 A1 = A0 + 1;
			const int32 B0 = (I + 1) * Cols + S;
			const int32 B1 = B0 + 1;

			Triangles.Add(A0);
			Triangles.Add(A1);
			Triangles.Add(B0);

			Triangles.Add(A1);
			Triangles.Add(B1);
			Triangles.Add(B0);
		}
	}

	VertexColors.Init(FLinearColor::White, Vertices.Num());

	DebugLog(FString::Printf(TEXT("  built tunnel mesh: %d rings, %d verts, %d U tiles"), NumRings, Vertices.Num(), UTiles));

	// NAME_None = engine picks a unique name, so regenerating can't collide
	// with a destroyed-but-not-yet-collected component. RF_Transient keeps the
	// generated geometry out of the saved level.
	UProceduralMeshComponent* ProcMesh = NewObject<UProceduralMeshComponent>(
		this, UProceduralMeshComponent::StaticClass(), NAME_None, RF_Transient);
	ProcMesh->SetupAttachment(GetRootComponent());
	ProcMesh->bUseAsyncCooking = true; // avoid a hitch cooking collision on play
	ProcMesh->RegisterComponent();
	AddInstanceComponent(ProcMesh);

	ProcMesh->CreateMeshSection_LinearColor(0, Vertices, Triangles, Normals, UVs, VertexColors, MeshTangents, bGenerateCollision);

	if (Material)
	{
		ProcMesh->SetMaterial(0, Material);
	}

	if (bGenerateCollision)
	{
		ProcMesh->SetCollisionEnabled(ECollisionEnabled::QueryAndPhysics);
		ProcMesh->SetCollisionObjectType(ECC_WorldStatic);
	}

	GeneratedComponents.Add(ProcMesh);
}

UHierarchicalInstancedStaticMeshComponent* ACaveSystemGenerator::CreateInstancedComponent(UStaticMesh* Mesh, UMaterialInterface* MaterialOverride, bool bCollision, const TArray<FTransform>& Transforms)
{
	if (!Mesh || Transforms.Num() == 0)
	{
		return nullptr;
	}

	UHierarchicalInstancedStaticMeshComponent* Comp = NewObject<UHierarchicalInstancedStaticMeshComponent>(
		this, UHierarchicalInstancedStaticMeshComponent::StaticClass(), NAME_None, RF_Transient);
	Comp->SetStaticMesh(Mesh);
	if (MaterialOverride)
	{
		Comp->SetMaterial(0, MaterialOverride);
	}
	Comp->SetupAttachment(GetRootComponent());
	Comp->SetCollisionEnabled(bCollision ? ECollisionEnabled::QueryAndPhysics : ECollisionEnabled::NoCollision);
	Comp->RegisterComponent();
	AddInstanceComponent(Comp);

	// Transforms are relative to this actor (the component is attached to the root).
	Comp->AddInstances(Transforms, false, false);

	GeneratedComponents.Add(Comp);
	return Comp;
}

// Scatters each DecorMeshes entry across the tunnel walls. One instanced
// component per entry, so thousands of rocks cost very little.
void ACaveSystemGenerator::BuildDecor()
{
	int32 TotalInstances = 0;

	for (const FCaveDecorEntry& Entry : DecorMeshes)
	{
		if (!Entry.Mesh || Entry.InstancesPerSegment <= 0.0f)
		{
			continue;
		}

		const float ScaleMin = FMath::Min(Entry.MinScale, Entry.MaxScale);
		const float ScaleMax = FMath::Max(Entry.MinScale, Entry.MaxScale);

		TArray<FTransform> Transforms;

		for (const FTunnelPath& Path : Paths)
		{
			const int32 NumRings = Path.Points.Num();
			if (NumRings < 2)
			{
				continue;
			}

			TArray<FVector> Tangents, Rights, Ups;
			ComputeRingFrames(Path, Tangents, Rights, Ups);

			for (int32 I = 0; I < NumRings - 1; ++I)
			{
				int32 Count = FMath::FloorToInt(Entry.InstancesPerSegment);
				if (Rng.FRand() < Entry.InstancesPerSegment - Count)
				{
					++Count;
				}

				for (int32 K = 0; K < Count; ++K)
				{
					const float T = Rng.FRand();
					const float Angle = Rng.FRand() * 2.0f * PI;

					const FVector Center = FMath::Lerp(Path.Points[I], Path.Points[I + 1], T);
					const float Radius = FMath::Lerp(Path.Radii[I], Path.Radii[I + 1], T);
					const FVector Right = FMath::Lerp(Rights[I], Rights[I + 1], T).GetSafeNormal();
					const FVector Up = FMath::Lerp(Ups[I], Ups[I + 1], T).GetSafeNormal();

					const FVector Radial = Right * FMath::Cos(Angle) + Up * FMath::Sin(Angle);
					const FVector Inward = -Radial;

					// Push outward so the base sits inside the rock, not floating.
					const FVector Location = Center + Radial * (Radius + Entry.EmbedDepthCm);

					const float Roll = Rng.FRand() * 2.0f * PI;
					FQuat Rotation;
					if (Entry.bAlignToWall)
					{
						const FQuat Base = FRotationMatrix::MakeFromZ(Inward).ToQuat();
						Rotation = FQuat(Inward, Roll) * Base;
					}
					else
					{
						Rotation = FQuat(FVector::UpVector, Roll);
					}

					const float Scale = Rng.FRandRange(ScaleMin, ScaleMax);
					Transforms.Add(FTransform(Rotation, Location, FVector(Scale)));
				}
			}
		}

		CreateInstancedComponent(Entry.Mesh, Entry.MaterialOverride, Entry.bGenerateCollision, Transforms);
		TotalInstances += Transforms.Num();
	}

	if (TotalInstances > 0)
	{
		DebugLog(FString::Printf(TEXT("Decor phase complete: %d instances"), TotalInstances));
	}
}

// Places ExitMarkerMesh at the end of every tunnel, facing along the
// direction the tunnel was travelling.
void ACaveSystemGenerator::BuildExitMarkers()
{
	if (!ExitMarkerMesh)
	{
		return;
	}

	TArray<FTransform> Transforms;
	for (int32 I = 0; I < ExitPoints.Num(); ++I)
	{
		const FQuat Rotation = ExitDirs.IsValidIndex(I) ? ExitDirs[I].Rotation().Quaternion() : FQuat::Identity;
		Transforms.Add(FTransform(Rotation, ExitPoints[I], ExitMarkerScale));
	}

	CreateInstancedComponent(ExitMarkerMesh, nullptr, bExitMarkerCollision, Transforms);
	DebugLog(FString::Printf(TEXT("Placed %d exit markers"), Transforms.Num()));
}

// Draws a debug sphere at every generated path point - useful for a single
// debug run to visually confirm the walk shape even if the tube mesh itself
// isn't rendering correctly yet. Expensive with large tunnel counts.
void ACaveSystemGenerator::DebugDrawPathPoints()
{
	UWorld* World = GetWorld();
	if (!World)
	{
		return;
	}

	int32 Count = 0;
	const FTransform& ActorXform = GetActorTransform();
	for (const FTunnelPath& Path : Paths)
	{
		for (const FVector& Point : Path.Points)
		{
			DrawDebugSphere(World, ActorXform.TransformPosition(Point), 15.0f, 8, FColor::Yellow, true);
			++Count;
		}
	}

	DebugLog(FString::Printf(TEXT("Spawned %d debug path point markers"), Count));
}

// Moves the first ACameraActor found in the level to frame the full
// generated cave network, computed from the bounding box of every path point.
void ACaveSystemGenerator::DebugAutofitCamera()
{
	if (Paths.Num() == 0 || Paths[0].Points.Num() == 0)
	{
		DebugLog(TEXT("[WARNING] Autofit skipped - no paths generated."));
		return;
	}

	FBox Bounds(Paths[0].Points[0], Paths[0].Points[0]);
	for (const FTunnelPath& Path : Paths)
	{
		for (const FVector& Pt : Path.Points)
		{
			Bounds += Pt;
		}
	}

	const FVector Center = Bounds.GetCenter();
	const float Extent = Bounds.GetSize().Size();

	UWorld* World = GetWorld();
	ACameraActor* Cam = World ? Cast<ACameraActor>(UGameplayStatics::GetActorOfClass(World, ACameraActor::StaticClass())) : nullptr;
	if (!Cam)
	{
		DebugLog(TEXT("[WARNING] No ACameraActor found in the level - can't autofit. ")
			TEXT("Place a CameraActor as a sibling (not a child) of the generator."));
		return;
	}

	const float Distance = FMath::Max(Extent * 0.75f, 1000.0f); // 1000cm floor
	const FVector WorldCenter = GetActorTransform().TransformPosition(Center);
	const FVector NewLocation = WorldCenter + FVector(Distance, 0.0f, Extent * 0.25f);

	Cam->SetActorLocation(NewLocation);
	Cam->SetActorRotation((WorldCenter - NewLocation).Rotation());

	DebugLog(FString::Printf(TEXT("Autofit camera: bounds center %s, extent %.1f, camera moved to %s"),
		*Center.ToString(), Extent, *NewLocation.ToString()));
}

void ACaveSystemGenerator::DebugLog(const FString& Message) const
{
	if (bDebugLogging)
	{
		UE_LOG(LogCaveGen, Log, TEXT("[CaveGen] %s"), *Message);
	}
}

float ACaveSystemGenerator::SampleNoise(float X, float Y, float Z) const
{
	return FMath::PerlinNoise3D(FVector(X, Y, Z) * NoiseFrequency);
}
