// SPDX-License-Identifier: MIT AND LicenseRef-Shores-of-Hazeron
// Portions ported from Shores of Hazeron, (c) Hazeron Freehold LLC, Shores of Hazeron License (see NOTICE): names of
// the game's functions, as its own symbol table has them.
//
// What reading a ship calls, beside the functions that the hook can't do without (core/binding.h). Each name is there in 2.0.9 and in
// 2.0.9.1. Binding::fn finds them. One that is missing takes away only the field that needs it.
#pragma once

namespace names {

// The state of a ship. All with the ship alone, but where it says so.
constexpr const char* kName = "_ZNK8DaVessel4NameEv";
constexpr const char* kDesignName = "_ZNK4DaSc10DesignNameEv";
constexpr const char* kAlertCondition = "_ZNK4DaSc22ApparentAlertConditionEv"; // what the alert screens show: the commander sets it, and damage
constexpr const char* kFuelPercent = "_ZNK8DaVessel11FuelPercentEv";
constexpr const char* kFuelCapacity = "_ZNK4DaSc12FuelCapacityEv";
constexpr const char* kCapacitorLevel = "_ZNK8DaVessel14CapacitorLevelEv";
constexpr const char* kCapacitorMax = "_ZNK4DaSc12CapacitorMaxEv";
constexpr const char* kDesignHitsStructural = "_ZNK4DaSc20DesignHitsStructuralEv";
constexpr const char* kHitsDamageStructural = "_ZNK8DaVessel20HitsDamageStructuralEv";
constexpr const char* kSystemIds = "_ZNK4DaSc9SystemIdsER4QSetI7AuSysIdEb"; // a set to add to, and whether the structural ones
constexpr const char* kSystemHits = "_ZNK4DaSc10SystemHitsERK7AuSysId";
constexpr const char* kSystemHitsLeft = "_ZNK4DaSc32SystemHitsRemainingSystemsLockedERK7AuSysId";
constexpr const char* kShieldUnitsWorking = "_ZNK8DaVessel18ShieldUnitsWorkingEv"; // what each side can hold now
constexpr const char* kSensorRange = "_ZNK4DaSc11SensorRangeEv";
constexpr const char* kSpeed = "_ZNK6DaAtom5SpeedEv";

// OsmShipState.on
constexpr const char* kPowerPlantWorking = "_ZNK8DaVessel17PowerPlantWorkingEv";
constexpr const char* kShieldsWorkingAndOn = "_ZNK8DaVessel19ShieldsWorkingAndOnEv";
constexpr const char* kSensorsWorking = "_ZNK8DaVessel14SensorsWorkingEv";
constexpr const char* kGravityDriveWorking = "_ZNK8DaVessel19GravityDriveWorkingEv";
constexpr const char* kIsAnyFtlDriveHot = "_ZNK4DaSc16IsAnyFTLDriveHotEv";
constexpr const char* kIsOnGround = "_ZNK6DaAtom10IsOnGroundEv";
// OsmShipState.fitted
constexpr const char* kHasPowerPlant = "_ZNK4DaSc13HasPowerPlantEv";
constexpr const char* kHasShields = "_ZNK4DaSc10HasShieldsEv";
constexpr const char* kHasSensors = "_ZNK4DaSc10HasSensorsEv";
constexpr const char* kHasManeuverDrive = "_ZNK4DaSc16HasManeuverDriveEv";
constexpr const char* kHasFtlDrive = "_ZNK4DaSc11HasFTLDriveEv";
constexpr const char* kHasCloakingShield = "_ZNK8DaVessel17HasCloakingShieldEv";

// Who is at a station (atom/entities/base/daatom.cpp:8467; atom/entities/actors/dacreature.h:255-262).
constexpr const char* kVisiblyOccupied = "_ZNK6DaAtom27ListVisiblyOccupiedConsolesEPK8DaPersonR4QSetItE";
constexpr const char* kListSubatoms = "_ZNK6DaAtom18ListNormalSubatomsER10DaAtomList";
constexpr const char* kStationSysId = "_ZNK10DaCreature12StationSysIdEv";
constexpr const char* kIsAiControlled = "_ZNK8DaPerson14IsAIControlledEv";
constexpr const char* kDynamicCast = "__dynamic_cast";
constexpr const char* kAtomType = "_ZTI6DaAtom";
constexpr const char* kPersonType = "_ZTI8DaPerson";

// Contacts, as DpStationSensor::Rx works them out (atom/parts/dpstationsensor.cpp:297-323). SensorScan is virtual: it is called through the
// environment atom's own table of functions, and so are Name and what a blip is asked.
constexpr const char* kFindEnvironmentAtom = "_ZNK6DaAtom19FindEnvironmentAtomEv";
constexpr const char* kEnvTransform = "_ZNK6DaAtom12EnvTransformEv";
constexpr const char* kEmpireId = "_ZNK6DaUnit8EmpireIdEv"; // of a ship and of a person: DaAtom's own answers 0
constexpr const char* kGunnerDomain = "_ZNK6DaAtom12GunnerDomainER4AuId";
constexpr const char* kFindIdRecursive = "_ZNK6DaAtom15FindIdRecursiveERK4AuId";
constexpr const char* kBlipListCopy = "_ZN16AuSensorBlipListC1ERKS_";
constexpr const char* kBlipListDestroy = "_ZN16AuSensorBlipListD1Ev";
constexpr const char* kStationType = "_ZTI9DpStation";
constexpr const char* kSensorStationType = "_ZTI15DpStationSensor";

constexpr const char* kAtomTable = "_ZTV6DaAtom";
constexpr const char* kAtomSensorScan =
    "_ZNK6DaAtom10SensorScanER16AuSensorBlipListRK7AuPointRK4AuIdjiS7_ffiS7_RSt13unordered_mapIjN5AuDef16POLITICAL_STANCEE14AuEmpireIdHashSt8equal_"
    "toIjESaISt4pairIKjSA_EEE";
constexpr const char* kAtomName = "_ZNK6DaAtom4NameEv";
constexpr const char* kBlipTable = "_ZTV12AuSensorBlip";
constexpr const char* kBlipStance = "_ZNK12AuSensorBlip15PoliticalStanceEv";
constexpr const char* kBlipLockedOn = "_ZNK12AuSensorBlip25IsEnemySpacecraftLockedOnEv";
constexpr const char* kBlipStarOrPlanet = "_ZNK12AuSensorBlip14IsStarOrPlanetEv";
// The base class has no body for these, so their entries are found in the table of one that has.
constexpr const char* kSpaceshipBlipTable = "_ZTV15AuBlipSpaceship";
constexpr const char* kSpaceshipBlipType = "_ZNK15AuBlipSpaceship4TypeEv";
constexpr const char* kSpaceshipBlipName = "_ZNK16AuBlipSpacecraft10ScreenNameEv";
constexpr const char* kSpaceshipBlipLines = "_ZNK16AuBlipSpacecraft9InfoLinesEPK6DaAtom";

// A part of a design. All virtual; their entries are found in the table of AuScMesh.
constexpr const char* kMeshTable = "_ZTV8AuScMesh";
constexpr const char* kMeshType = "_ZNK8AuScMesh4TypeEv";
constexpr const char* kMeshExtents = "_ZNK12AuScMeshBase12ModelExtentsER7AuPointS1_";
constexpr const char* kMeshSystem = "_ZNK12AuScMeshBase13SightedSystemEt";

// API 1.3 verified out-of-line & weak symbols (present in Win 2.0.9, Win 2.0.9.1, Win 2.0.9.6, Linux 2.0.9.6).
constexpr const char* kSetRenderLights =
    "_ZN6DaAtom15SetRenderLightsER11AuGLEffectsRK5QListI7AuGLSunERKS2_I9AuGLLightEf";
constexpr const char* kAtomRenderSc =
    "_ZN6DaAtom8RenderScERK11AuMatrix4x4R16AuAtomRenderInfoR17AuModelMatrixHashPK8DaPersonR10DaAtomListSB_SB_SB_SB_SB_10RENDERPASS";
constexpr const char* kEndSunShadowMap = "_ZN6AuGLSL15EndSunShadowMapERK19AuSunShadowCascadesS2_";
constexpr const char* kEndLightShadowMaps = "_ZN6AuGLSL18EndLightShadowMapsERK17AuLightShadowMaps";
constexpr const char* kGlobeRenderSunShadowDepth =
    "_ZN12DaWorldGlobe20RenderSunShadowDepthER16AuAtomRenderInfoR17AuModelMatrixHashPK8DaPersonR15AuSunShadowPass";
constexpr const char* kRingRenderSunShadowDepth =
    "_ZN18DaWorldRingSection20RenderSunShadowDepthER16AuAtomRenderInfoR17AuModelMatrixHashPK8DaPersonR15AuSunShadowPass";
constexpr const char* kCreatureRenderSunShadowDepth =
    "_ZN10DaCreature20RenderSunShadowDepthER16AuAtomRenderInfoR17AuModelMatrixHashPK8DaPersonR15AuSunShadowPass";
constexpr const char* kCreatureRenderLast =
    "_ZN10DaCreature10RenderLastERK11AuMatrix4x4R16AuAtomRenderInfoR17AuModelMatrixHashPK8DaPersonR10DaAtomListSB_SB_SB_SB_SB_";
constexpr const char* kNpcRenderEnvObj =
    "_ZN5DaNpc23RenderEnvironmentObjectERK11AuMatrix4x4R16AuAtomRenderInfoR17AuModelMatrixHashPK8DaPersonR15AuRenderLastMap10RENDERPASSR10DaAtomListSE_SE_SE_SE_SE_";
constexpr const char* kCreatureRenderEnvObj =
    "_ZN10DaCreature23RenderEnvironmentObjectERK11AuMatrix4x4R16AuAtomRenderInfoR17AuModelMatrixHashPK8DaPersonR15AuRenderLastMap10RENDERPASSR10DaAtomListSE_SE_SE_SE_SE_";
constexpr const char* kRenderInteractPrompt = "_ZN14AuDesignerView20RenderInteractPromptEv";
constexpr const char* kUpdateInteract = "_ZN14AuDesignerView14UpdateInteractEP8DaPersonR19DiControlInputArrayRK4AuIdjbRK7AuPointi";
constexpr const char* kPersonInteractPrompt = "_ZNK8DaPerson14InteractPromptERK4AuIdjRK7AuPointbR7QString";
constexpr const char* kScPartsOldPlan = "_ZNK9AuScParts7OldPlanEv";
constexpr const char* kAtomIsInAtmosphere = "_ZNK6DaAtom14IsInAtmosphereEv";
constexpr const char* kAtomIsInSpacecraft = "_ZNK6DaAtom14IsInSpacecraftEv";
constexpr const char* kAtomParent = "_ZNK6DaAtom6ParentEv";
constexpr const char* kAtomLocation = "_ZNK6DaAtom8LocationEv";
constexpr const char* kAtomRotation = "_ZNK6DaAtom8RotationEv";
constexpr const char* kEmpireCapitolSpecies = "_ZNK8DgEmpire14CapitolSpeciesEv";
constexpr const char* kGlobeQuerySunlight = "_ZNK12DaWorldGlobe13QuerySunlightERK7AuPoint";
constexpr const char* kGlobeCompassVectors = "_ZNK12DaWorldGlobe14CompassVectorsERK7AuPointRS0_S3_S3_";
constexpr const char* kGlobeWindAt = "_ZNK12DaWorldGlobe6WindAtERK10AuGlobeLLF";
constexpr const char* kGlobeWeatherAt = "_ZNK12DaWorldGlobe9WeatherAtERK10AuGlobeLLFfRfS3_S3_";
constexpr const char* kGlobeWxProfile = "_ZNK12DaWorldGlobe9WxProfileEv";
constexpr const char* kRingQuerySunlight = "_ZNK18DaWorldRingSection13QuerySunlightERK7AuPoint";
constexpr const char* kRingWindAt = "_ZNK18DaWorldRingSection6WindAtERK10AuGlobeLLF";
constexpr const char* kRingWeatherAt = "_ZNK18DaWorldRingSection9WeatherAtERK10AuGlobeLLFfRfS3_S3_";
constexpr const char* kRingWxProfile = "_ZNK18DaWorldRingSection9WxProfileEv";
constexpr const char* kWorldSeaDepthAt = "_ZNK9DaWorldLL10SeaDepthAtERK7AuPoint";
constexpr const char* kWorldRoadNetSurfaceAt =
    "_ZNK9DaWorldLL16RoadNetSurfaceAtERK20AuGeologicalFeaturesRK9AuGlobeLLRfRhRbPhd";
constexpr const char* kWorldRoadNetTubeFloorAt =
    "_ZNK9DaWorldLL18RoadNetTubeFloorAtERK20AuGeologicalFeaturesRK9AuGlobeLLRd";
constexpr const char* kWorldTerrainAltitudeMSLPave =
    "_ZNK9DaWorldLL22TerrainAltitudeMSLPaveERK9AuGlobeLLRbRiS3_S3_RN5AuDef13WORLDTEX_TYPEER11COMMODITYIDRdS9_SA_";
constexpr const char* kSphereSurfaceAltitudeMSL = "_ZNK13DaWorldSphere18SurfaceAltitudeMSLERK9AuGlobeLL";
constexpr const char* kRingSurfaceAltitudeMSL = "_ZNK18DaWorldRingSection18SurfaceAltitudeMSLERK9AuGlobeLL";
constexpr const char* kSphereLocOfLL = "_ZNK13DaWorldSphere7LocOfLLERK9AuGlobeLL";
constexpr const char* kSphereLLOfLoc = "_ZNK13DaWorldSphere7LLOfLocER9AuGlobeLLRK7AuPoint";
constexpr const char* kRingLocOfLL = "_ZNK18DaWorldRingSection7LocOfLLERK9AuGlobeLL";
constexpr const char* kRingLLOfLoc = "_ZNK18DaWorldRingSection7LLOfLocER9AuGlobeLLRK7AuPoint";
constexpr const char* kWxHazardAt = "_ZN10AuWxHazard2AtERK7DaWorldxRfRb";
constexpr const char* kWxProfileOf = "_ZN11AuWxProfile2OfERK7DaWorld";
constexpr const char* kWxProfileCondition = "_ZNK11AuWxProfile9ConditionEfffRf";
constexpr const char* kBdFloorHt = "_ZNK4DaBd7FloorHtERK7AuPointS2_RdRbS4_RS0_bPK6DaAtom";
constexpr const char* kBdDesignClosestEntrance =
    "_ZNK10AuBdDesign15ClosestEntranceER7AuPointRtS2_RKS0_bbRK15AuDoorStateHashRK10AuLiftHash";
constexpr const char* kBdLockDesign = "_ZNK4DaBd10LockDesignEv";
constexpr const char* kBdUnlockDesign = "_ZNK4DaBd12UnlockDesignEv";
constexpr const char* kBdCreateDeviceObjects = "_ZN4DaBd19CreateDeviceObjectsER16AuAtomRenderInfo";
constexpr const char* kBdDesignId = "_ZNK4DaBd8DesignIdEv";
constexpr const char* kBdDesignParts = "_ZNK10AuBdDesign5PartsEv";
constexpr const char* kBdCapitolId = "_ZNK4DaBd9CapitolIdEv";
constexpr const char* kBdFenceSegments = "_ZNK4DaBd13FenceSegmentsER14AuSegmentArray";
constexpr const char* kBdFenceSegmentsHash = "_ZNK4DaBd13FenceSegmentsER5QHashIj14AuSegmentArrayE";
constexpr const char* kBdInteriorAmbientLight = "_ZNK4DaBd20InteriorAmbientLightERK7QStringRfS3_S3_Rb";
constexpr const char* kBdIsMilitary = "_ZNK4DaBd10IsMilitaryEv";
constexpr const char* kBdIsPlatform = "_ZNK4DaBd10IsPlatformEv";
constexpr const char* kBdAirPressure = "_ZNK4DaBd11AirPressureERK7QString";
constexpr const char* kBdIsInsideAirBreathable = "_ZNK4DaBd21IsInsideAirBreathableEv";
constexpr const char* kBdStructure = "_ZNK4DaBd9StructureEv";
constexpr const char* kBdIsVisibleNearWorld = "_ZNK4DaBd18IsVisibleNearWorldEv";
constexpr const char* kBdResidentSpecies = "_ZNK4DaBd15ResidentSpeciesEv";
constexpr const char* kScInteriorAmbientLight = "_ZNK4DaSc20InteriorAmbientLightERK7QStringRfS3_S3_Rb";
constexpr const char* kScCryoBerths = "_ZNK4DaSc10CryoBerthsEv";
constexpr const char* kScStructure = "_ZNK4DaSc9StructureEv";
constexpr const char* kScCargoCapacityVolume = "_ZNK4DaSc19CargoCapacityVolumeEv";
constexpr const char* kVesselCargoTotalVolume = "_ZNK8DaVessel16CargoTotalVolumeEv";
constexpr const char* kVesselStationTradeRange = "_ZNK8DaVessel17StationTradeRangeEv";
constexpr const char* kScPartsRoomIsSunlit = "_ZNK9AuScParts12RoomIsSunlitERK7QString";
constexpr const char* kScPartsRoomLight = "_ZNK9AuScParts9RoomLightERK7QString";
constexpr const char* kScPartsHasBar = "_ZNK9AuScParts6HasBarEv";
constexpr const char* kScPartsHasPantry = "_ZNK9AuScParts9HasPantryEv";
constexpr const char* kScOldPlanRoomIsSunlit = "_ZNK11AuScOldPlan12RoomIsSunlitEi";
constexpr const char* kScOldPlanRoomLight = "_ZNK11AuScOldPlan9RoomLightEi";
constexpr const char* kDesignRoomVoidIsSunlit = "_ZNK8AuDesign16RoomVoidIsSunlitEt";
constexpr const char* kDesignRoomLight = "_ZNK8AuDesign9RoomLightERK7QString";
constexpr const char* kWorldCachedRoadNet = "_ZNK9DaWorldLL13CachedRoadNetEv";
constexpr const char* kWorldEnclosureContaining = "_ZNK9DaWorldLL19EnclosureContainingERK7AuPoint";
constexpr const char* kCreatureCurrentHitPoints = "_ZNK10DaCreature16CurrentHitPointsEv";
constexpr const char* kCreatureMaxHitPoints = "_ZNK10DaCreature12MaxHitPointsEv";
constexpr const char* kCreatureSpecies = "_ZNK10DaCreature7SpeciesEv";
constexpr const char* kCreatureSpeciesName = "_ZNK10DaCreature11SpeciesNameEv";
constexpr const char* kCreatureIsAlert = "_ZNK10DaCreature7IsAlertEv";
constexpr const char* kCreatureIsBodyDead = "_ZNK10DaCreature10IsBodyDeadEv";
constexpr const char* kCreatureIsBodyDying = "_ZNK10DaCreature11IsBodyDyingEv";
constexpr const char* kCreatureIsCrouched = "_ZNK10DaCreature10IsCrouchedEv";
constexpr const char* kCreatureIsProne = "_ZNK10DaCreature7IsProneEv";
constexpr const char* kCreatureIsSwimming = "_ZNK10DaCreature10IsSwimmingEv";
constexpr const char* kCreatureIsFlying = "_ZNK10DaCreature8IsFlyingEv";
constexpr const char* kCreatureIsInBerth = "_ZNK10DaCreature9IsInBerthEv";
constexpr const char* kCreatureIsClimbingLadder = "_ZNK10DaCreature16IsClimbingLadderEv";
constexpr const char* kSentientIsAlert = "_ZNK10DaSentient7IsAlertEv";
constexpr const char* kSentientSpokeRecently = "_ZNK10DaSentient13SpokeRecentlyEi";
constexpr const char* kPersonIsInvisibleOffLine = "_ZNK8DaPerson18IsInvisibleOffLineEv";
constexpr const char* kSpeciesName = "_ZNK9AuSpecies4NameEv";
constexpr const char* kSpeciesNameOrDesc = "_ZNK9AuSpecies10NameOrDescEv";
constexpr const char* kSpeciesDestroy = "_ZN9AuSpeciesD1Ev";
constexpr const char* kBdCityName = "_ZNK4DaBd8CityNameEv";
constexpr const char* kBdPopulation = "_ZNK4DaBd10PopulationEv";
constexpr const char* kGasGiantQuerySunlight = "_ZNK15DaWorldGasGiant13QuerySunlightERK7AuPoint";
constexpr const char* kGlobeBreathable = "_ZNK12DaWorldGlobe23HasBreathableAtmosphereEv";
constexpr const char* kRingBreathable = "_ZNK18DaWorldRingSection23HasBreathableAtmosphereEv";
constexpr const char* kGlobeHydrographics = "_ZNK12DaWorldGlobe13HydrographicsEv";
constexpr const char* kRingHydrographics = "_ZNK18DaWorldRingSection13HydrographicsEv";
constexpr const char* kWorldSetRoadRef = "_ZN9DaWorldLL10SetRoadRefEbd"; // static, as the next
constexpr const char* kWorldRoadRef = "_ZN9DaWorldLL7RoadRefERd";
constexpr const char* kWorldSceneRenderParameters =
    "_ZNK9DaWorldLL21SceneRenderParametersEPK6DaAtomRfS3_S3_S3_S3_S3_S3_bRb";
constexpr const char* kAtomFindStar = "_ZNK6DaAtom8FindStarEv";
constexpr const char* kStarFindRingRefSection = "_ZNK6DaStar29FindRingworldReferenceSectionEv";
constexpr const char* kSphereCalcAngleOfRotation = "_ZNK13DaWorldSphere19CalcAngleOfRotationEv";
constexpr const char* kRingCalcAngleOfRotation = "_ZNK18DaWorldRingSection19CalcAngleOfRotationEv";
constexpr const char* kAuGlobalPtr = "gp_AuGlobal";
constexpr const char* kGeoRoadTable = "_ZTV16AuGeoRoadAsphalt";
constexpr const char* kGeoRoadType = "_ZNK16AuGeoRoadAsphalt4TypeEv";
constexpr const char* kOldPlanRoomName = "_ZNK11AuScOldPlan8RoomNameEi";
constexpr const char* kOldPlanRoomAccess = "_ZNK11AuScOldPlan10RoomAccessEi";
constexpr const char* kOldPlanHullExtents = "_ZNK11AuScOldPlan11HullExtentsER7AuPointS1_";
constexpr const char* kOldPlanModelRoomIdAt = "_ZNK14AuOldPlanModel8RoomIdAtERK7AuPoint";
constexpr const char* kScPartsRoomVoidGravityUp = "_ZNK9AuScParts17RoomVoidGravityUpEtRK10AuLiftHash";
constexpr const char* kScPartsRoomVoidIsSunlit = "_ZNK9AuScParts16RoomVoidIsSunlitEt";
constexpr const char* kScPartsRoomLightId = "_ZNK9AuScParts9RoomLightEt";
constexpr const char* kScPartsRoomVoidContainingLoc = "_ZNK9AuScParts21RoomVoidContainingLocERK7AuPoint";
constexpr const char* kScFloorHt = "_ZNK4DaSc7FloorHtERK7AuPointS2_RdRbS4_RS0_bPK6DaAtom";
constexpr const char* kScIsPathBlocked = "_ZN4DaSc13IsPathBlockedERK7AuPointS2_RS0_S3_PK6DaAtom";
constexpr const char* kNameListClientChoices = "_ZN15AuNameListCombo13ClientChoicesEj";
constexpr const char* kNameListChoicesDtor = "_ZN17AuNameListChoicesD1Ev";
constexpr const char* kNameListChoicesResolve = "_ZNK17AuNameListChoices7ResolveEyyyPNS_5LEVELE";
constexpr const char* kNameListRefDtor = "_ZN13AuNameListRefD1Ev";
constexpr const char* kNameListRefList = "_ZNK13AuNameListRef4ListEv";
constexpr const char* kNameListPersonName = "_ZNK10AuNameList10PersonNameER6AuDiceNS_3SEXE";
constexpr const char* kNameListClassic = "_ZN10AuNameList7ClassicEv";
constexpr const char* kGlobeRadius = "_ZNK12DaWorldGlobe11GlobeRadiusEv";
constexpr const char* kRingCompassVectors = "_ZNK18DaWorldRingSection14CompassVectorsERK7AuPointRS0_S3_S3_";
constexpr const char* kNpcRole = "_ZNK5DaNpc7NpcRoleEv";
constexpr const char* kNpcSetIndestructible = "_ZN5DaNpc17SetIndestructibleEb";
constexpr const char* kNpcSetCompanion = "_ZN5DaNpc12SetCompanionERK4AuId";
constexpr const char* kCitizenAssignedShip = "_ZNK9DaCitizen12AssignedShipEv";
constexpr const char* kCitizenLockGearForRead = "_ZNK9DaCitizen15LockGearForReadEv";
constexpr const char* kCitizenUnlockGear = "_ZNK9DaCitizen10UnlockGearEv";
constexpr const char* kSentientOrder = "_ZNK10DaSentient5OrderEv";
constexpr const char* kSentientOrderTarget = "_ZNK10DaSentient11OrderTargetEv";
constexpr const char* kNpcTable = "_ZTV5DaNpc";
constexpr const char* kCreatureTable = "_ZTV10DaCreature";
constexpr const char* kWorldGlobeTable = "_ZTV12DaWorldGlobe";
constexpr const char* kWorldRingSectionTable = "_ZTV18DaWorldRingSection";
// The third kind of world. DaWorldSphere, the base of the globe and of this one, is abstract (daworldsphere.h:45), so its table is
// never an object's.
constexpr const char* kWorldGasGiantTable = "_ZTV15DaWorldGasGiant";
constexpr const char* kWorldSphereTable = kWorldGasGiantTable;
constexpr const char* kBdTable = "_ZTV4DaBd";

// All of the above.
constexpr const char* const kAll[] = {
    kName, kDesignName, kAlertCondition, kFuelPercent, kFuelCapacity, kCapacitorLevel, kCapacitorMax, kDesignHitsStructural, kHitsDamageStructural, kSystemIds, kSystemHits,
    kSystemHitsLeft, kShieldUnitsWorking, kSensorRange, kSpeed, kPowerPlantWorking, kShieldsWorkingAndOn, kSensorsWorking, kGravityDriveWorking, kIsAnyFtlDriveHot, kIsOnGround,
    kHasPowerPlant, kHasShields, kHasSensors, kHasManeuverDrive, kHasFtlDrive, kHasCloakingShield, kVisiblyOccupied, kListSubatoms, kStationSysId, kIsAiControlled, kDynamicCast,
    kAtomType, kPersonType, kFindEnvironmentAtom, kEnvTransform, kEmpireId, kGunnerDomain, kFindIdRecursive, kBlipListCopy, kBlipListDestroy, kStationType, kSensorStationType,
    kAtomTable, kAtomSensorScan, kAtomName, kBlipTable, kBlipStance, kBlipLockedOn, kBlipStarOrPlanet, kSpaceshipBlipTable, kSpaceshipBlipType, kSpaceshipBlipName, kSpaceshipBlipLines,
    kMeshTable, kMeshType, kMeshExtents, kMeshSystem,
};
// The ones that are called through an object's own table: a table to find the entry in, and the function that has it there.
struct Entry
{
    const char* table;
    const char* function;
};
constexpr Entry kEntries[] = {
    {kAtomTable, kAtomSensorScan}, {kAtomTable, kAtomName}, {kBlipTable, kBlipStance}, {kBlipTable, kBlipLockedOn}, {kBlipTable, kBlipStarOrPlanet},
    {kSpaceshipBlipTable, kSpaceshipBlipType}, {kSpaceshipBlipTable, kSpaceshipBlipName}, {kSpaceshipBlipTable, kSpaceshipBlipLines},
    {kMeshTable, kMeshType}, {kMeshTable, kMeshExtents}, {kMeshTable, kMeshSystem},
};

} // namespace names
