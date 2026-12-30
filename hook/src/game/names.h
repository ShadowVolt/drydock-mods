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
