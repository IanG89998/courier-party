// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include <cstdint>

namespace game::addr
{
    constexpr uintptr_t kThePlayer = 0x011DEA3C;
    constexpr uintptr_t kWorldSceneGraph = 0x011DEB7C;
    constexpr uint32_t kSceneGraphCamera = 0xAC;
    constexpr uintptr_t kTesPick = 0x00458440;
    constexpr uintptr_t kRefFromNode = 0x0056F930;
    constexpr uintptr_t kRefFullName = 0x0055D520;
    constexpr uintptr_t kAudioSingleton = 0x00453A70;
    constexpr uintptr_t kSoundHandleByEditorId = 0x00AD7550;
    constexpr uintptr_t kSoundHandlePlay = 0x00AD8830;
    constexpr uintptr_t kFormMap = 0x011C54C0;
    constexpr uintptr_t kFormHeapFree = 0x00401030;
    constexpr uintptr_t kFormHeapAllocate = 0x00401000;
    constexpr uintptr_t kCreateFormInstance = 0x00465110;   // a new form of this type, as xNVSE has it
    constexpr uintptr_t kBuildLevelledBase = 0x0047D130;
    constexpr uintptr_t kActorSetWeaponOut = 0x008A6840;
    constexpr uintptr_t kActorEquipObject = 0x0088C830;
    constexpr uintptr_t kMobileObjectJump = 0x00930640;
    constexpr int kActorReloadSlot = 0x3E8 / 4;
    constexpr uintptr_t kExtraListGetByType = 0x00410220;
    // The game's queues of references to switch off and on, which its Disable and Enable commands feed once they've
    // checked for an enable parent. (Found by LoAlCo.)
    constexpr uintptr_t kQueueDisable = 0x005AA500;
    constexpr uintptr_t kQueueEnable = 0x005AA580;
    constexpr uintptr_t kUnqueueEnableState = 0x005AA5D0;
    constexpr uintptr_t kExtraListAdd = 0x0040FF60;
    constexpr uintptr_t kRemoveFollowerExtra = 0x00422720;
    // follower_guard.cpp: ExtraDataList::RemoveFollower; ProcessLists::NullOutTargetRef, which reads the followers of every
    // NPC when one is switched off or freed; and the function that runs the NPCs nearby on an AI thread
    constexpr uintptr_t kRemoveFollower = 0x00422690;
    constexpr uintptr_t kNullOutTargetRef = 0x0096F600;
    constexpr uintptr_t kRunHighProcesses = 0x0096BCD0;
    // load_level.cpp: MobileObject::LoadGame and the function after it; in it the calls of MobileObject::ChangeProcessLevel
    // and TESObjectREFR::LoadGame. Actor::MovetoHigh.
    constexpr uintptr_t kMobileLoadGame = 0x00932A00;
    constexpr uintptr_t kMobileLoadGameEnd = 0x00932B70;
    constexpr uintptr_t kMobileChangeLevel = 0x009319C0;
    constexpr uintptr_t kRefLoadGame = 0x005623D0;
    constexpr uintptr_t kActorMoveToHigh = 0x00881D30;
    // lab only (dev/half_loaded.cpp): the save game's object, its list of forms that wait for InitForms, their count; the form
    // in an entry of it
    constexpr uintptr_t kSaveLoadSingleton = 0x011DDF38;
    constexpr uint32_t kSaveLoadBuffers = 0x28;
    constexpr uint32_t kSaveLoadBufferCount = 0x2C;
    constexpr uint32_t kLoadBufferForm = 0x24;
    // lab tests only: ExtraDataList::AddFollower, TESObjectREFR::Disable
    constexpr uintptr_t kAddFollower = 0x00422480, kDisableRef = 0x00574400;
    constexpr uintptr_t kCompassTargetSet = 0x00966F20;
    constexpr uintptr_t kCompassTargetRemove = 0x00967350;
    constexpr uintptr_t kContainerMenu = 0x011D93F8;
    constexpr uintptr_t kCreateContainerMenu = 0x00704ED0;   // Interface::CreateContainerMenu(ref, mode)
    constexpr uintptr_t kHandleQueuedMenuOpen = 0x007094F0;   // Interface::HandleQueuedMenuOpen
    constexpr uintptr_t kBarterMenu = 0x011D8FA4;
    constexpr uintptr_t kSleepWaitMenu = 0x011DA920;
    constexpr uintptr_t kSleepWaitClickSlot = 0x010763B8;
    constexpr uintptr_t kSleepWaitClick = 0x007C0220;
    constexpr uintptr_t kSleepWaitHoursValue = 0x011DA918;
    constexpr uintptr_t kShowSleepWaitMenu = 0x007BFC30;
    constexpr uintptr_t kTileGetValueFloat = 0x00A011B0;
    constexpr uintptr_t kTileSetValueFloat = 0x00A012D0;
    constexpr uintptr_t kLoadSave = 0x00850760;
    constexpr uintptr_t kStartMenuOptions = 0x011DAB88;
    constexpr uintptr_t kMakeStartMenuOptionsCall = 0x007CB886;
    constexpr uintptr_t kMakeStartMenuOptions = 0x007CC6E0;
    constexpr uintptr_t kStartMenuOptionInit = 0x007CE620;
    constexpr uintptr_t kSimpleArrayAppend = 0x007CB2E0;
    constexpr uintptr_t kLoadOption = 0x007D0680;
    constexpr uintptr_t kExitGameOption = 0x007D0BF0;
    constexpr uintptr_t kExplosionInitSlot = 0x0108F108;
    constexpr uintptr_t kExplosionInit = 0x009ACD60;
    constexpr uint32_t kExplosionSource = 0xC8;
    constexpr uintptr_t kAiThreadsRunning = 0x011DFA19;
    constexpr uint32_t kExplosionProcess = 0x68;
    constexpr uintptr_t kAlwaysActiveSetting = 0x011DEED8;
    constexpr uintptr_t kGameTimeGlobals = 0x011DE7B8;
    constexpr uintptr_t kSkySingleton = 0x011DEA20;
    constexpr uintptr_t kSetActionRef = 0x00572E10;
    constexpr uintptr_t kGetActionRef = 0x00572E30;
    constexpr uintptr_t kRunRefScript = 0x00565870;
    constexpr uint32_t kGameTimeReload = 0x1C;
    constexpr uintptr_t kHardcoreSleepMark = 0x011E0D74;
    constexpr uintptr_t kHardcoreWaterMark = 0x011E0D78;
    constexpr uintptr_t kHardcoreFoodMark = 0x011E0D7C;
    constexpr uint32_t kPlayerIsHardcore = 0x7BC;
    constexpr uintptr_t kMessageMenu = 0x011DA4F0;
    constexpr uint32_t kMessageMenuText = 0x34;
    constexpr uint32_t kMessageMenuButtons = 0x40;
    constexpr uintptr_t kTileSetString = 0x00A01350;
    constexpr uintptr_t kTileGetValue = 0x00A01000;
    constexpr uint32_t kTileValueString = 0xFC4;
    constexpr uintptr_t kInterfaceManager = 0x011D8A80;
    constexpr uintptr_t kNiAVObjectUpdate = 0x00A59C60;
    constexpr uintptr_t kDisplayHeightSetting = 0x011C718C, kMenuUnitsPerPixel = 0x011D8A48;
    constexpr uintptr_t kDisplayWidthSetting = 0x011C73DC;
    constexpr uint32_t kMenuStack = 0x114;
    constexpr int kMenuStackSlots = 10;
    constexpr uintptr_t kMessageBoxBusy = 0x011DA4EC;
    constexpr uintptr_t kShowMessageBox = 0x00703E80;
    constexpr uintptr_t kTakeMessageBoxButton = 0x00703FA0;
    constexpr uintptr_t kRunnerAfterLine = 0x005E101F;   // in ScriptRunner::Run, behind its call of EvaluateLine (0x5E1550)
    constexpr uintptr_t kScriptBlocks = 0x0118E2F0;   // CommandInfo[38]: GameMode, MenuMode, OnActivate...
    constexpr uintptr_t kDataHandler = 0x011C3F2C;
    constexpr uintptr_t kQuestObjectiveVtbl = 0x01047088;
    constexpr uintptr_t kIsInventoryObjectType = 0x00481F30;
    constexpr uintptr_t kActorReload = 0x008A8420;
    constexpr uintptr_t kAnimGroupInfos = 0x011977D8;
    constexpr uint32_t kAnimGroupCount = 245;
    constexpr uint32_t kAnimGroupInfoSize = 0x24;
    constexpr uintptr_t kProcessManager = 0x011E0E80;
    constexpr uintptr_t kTopicInfoRunResultScript = 0x0061F170;
    constexpr uintptr_t kTerminalRunEntry = 0x00501830;
    constexpr uintptr_t kTerminalRunEntryCalls[2] = {0x00758160, 0x0075819A};
    constexpr uintptr_t kComputersMenu = 0x011D9334;
    constexpr uintptr_t kGetExperiencePoints = 0x006705B0;   // ExperiencePoints::GetExperiencePoints(activity, tier)
    constexpr uintptr_t kLockLevelToTier = 0x00430B40;   // REFR_LOCK::NumericValueToEnum(level): 0-4, 5 needs a key
    constexpr uintptr_t kTerminalHackTier = 0x005011A0;   // BGSTerminal::GetHackDifficultyLockLevel(ref): 0-4, 5 needs a key
    constexpr uintptr_t kRefGetOwner = 0x00567790;   // TESObjectREFR::GetOwner: the NPC or faction that owns it
    constexpr uintptr_t kAlignmentForKarma = 0x0047E040;   // TESActorBaseData::GetAlignmentForKarma: 2 evil, 4 very evil
    constexpr uintptr_t kAddFactionMinorCrime = 0x008B7C00;   // Actor::AddFactionMinorCrime(count, modReputation)
    constexpr uintptr_t kCrimeWitnesses = 0x00970F60;   // ProcessLists::SendCrimetoHighList(crime): who noticed the criminal
    constexpr size_t kCrimeWitnessesSize = 0x279;
    constexpr uintptr_t kStartCombatCommand = 0x005C1750;   // Script::StartCombatFunction
    constexpr size_t kStartCombatCommandSize = 0x2A7;
    constexpr uintptr_t kIsInDialogue = 0x009336C0;   // MobileObject::IsinDialogue: runs the package of a conversation
    constexpr uintptr_t kMurderAlarm = 0x008C09E0;   // Actor::MurderAlarm(killer), of the victim
    constexpr size_t kMurderAlarmSize = 0x4DA;
    constexpr uintptr_t kDoDeathStuff = 0x008B01C0;   // Actor::DoDeathStuff, some frames after the kill: raises that alarm
    constexpr size_t kDoDeathStuffSize = 0x360;
    constexpr uintptr_t kInitLeveledItems = 0x004D1440;   // InventoryChanges::InitLeveledItems: rolls a container's lists
    constexpr uintptr_t kKarmaModStealing = 0x011CDE20;   // the fKarmaModStealing setting
    constexpr uintptr_t kPickpocketAlarm = 0x008C00E0;   // Actor::PickpocketAlarm(victim, 0, 0)
    constexpr uintptr_t kPickpocketCheck = 0x0075E0B0;   // ContainerMenu::PickpocketCheck(victim, value)
    constexpr size_t kPickpocketCheckSize = 0x180;
    constexpr uintptr_t kContainerSwitch = 0x0075D6B0;   // ContainerMenu::SwitchContainer(tile, entry, count)
    constexpr uintptr_t kPlantExplosive = 0x009BD5C0;   // BGSProjectile::InitLiveGrenade(projectile, by, victim, weapon)
    constexpr uintptr_t kContainerTakeAll = 0x0075DA60;   // ContainerMenu::TakeAllFn
    constexpr uintptr_t kContainerItemSelected = 0x0075DC80;   // ContainerMenu::ItemSelectCallback(count)
    constexpr uintptr_t kContainerSelected = 0x011D93FC;   // the entry that was clicked
    constexpr uintptr_t kRefActivate = 0x00573170;
    constexpr uintptr_t kDoorActivate = 0x005180B0;   // TESObjectDOOR::Activate(door, who, ...)
    constexpr uintptr_t kQueueMenuCreate = 0x00709470;   // Interface::QueueMenuCreate(menu, ref, greeting, speak as, mode, modeless)
    constexpr uint32_t kQueuedDialogMenu = 4;
    constexpr uintptr_t kCombatTakeFromContainerCall = 0x009CAA4F;
    // InventoryChanges' item list from a save: each entry is read by ItemChange::LoadGame, and dropped when its form is null
    constexpr uintptr_t kInventoryLoadItems = 0x004D4160;
    constexpr uintptr_t kInventoryLoadItemsEnd = 0x004D42F0;
    constexpr uintptr_t kItemChangeLoadGame = 0x004BEE00;
    constexpr uint32_t kItemChangeForm = 0x08;
    constexpr uintptr_t kIsContainerItemType = 0x00481F30;   // TESContainer::IsValidContainerType(form type)
    // BGSSaveLoadGame::ClearForm (thiscall, the form; ret 4) and the two load steps that call it on a form found by ID
    constexpr uintptr_t kSaveLoadClearForm = 0x0084A880;
    constexpr uintptr_t kSaveLoadDeleteForm = 0x0084A9F0;   // thiscall, the form; ret 4: runs its destructor
    constexpr uintptr_t kCellRemoveReference = 0x0054CA90;   // TESObjectCELL::RemoveReference, thiscall, the object; ret 4
    constexpr uintptr_t kSaveLoadLoadGame = 0x00847DF0;
    constexpr uintptr_t kSaveLoadLoadGameEnd = 0x00848CA0;
    constexpr uintptr_t kSaveLoadCheckInitialData = 0x00849D00;
    constexpr uintptr_t kSaveLoadCheckInitialDataEnd = 0x0084A360;
    constexpr uintptr_t kTopicInfoGetResultScript = 0x0061EB60;
    constexpr uintptr_t kDialogMenu = 0x011D9510;
    constexpr uintptr_t kDialogMenuDoIdle = 0x00762950;   // DialogMenu::DoIdle, a slot of its vtable
    constexpr uintptr_t kDialogMenuInfo = 0x011D9518;   // the line now said, until its end script has run
    constexpr uintptr_t kTopicInfoSetSaidOnce = 0x0061F220;
    constexpr uintptr_t kTopicInfoAddTopicList = 0x0061F150;   // makes known the topics the line lists
    constexpr uintptr_t kShowSubtitle = 0x00705210;
    constexpr int kProcessSaySlot = 0x2A4 / 4;
    constexpr uintptr_t kPickLineCall = 0x0061B361;
    constexpr uintptr_t kPickLine = 0x0061A790;
    constexpr uintptr_t kDetectionTeammateCall = 0x00973817;
    // An actor's look around (HighProcess::EvaluateCombatDetection): its call for each other actor, and the step that
    // may make it an onlooker of someone's fight, with where that asks for the fight and its target (onlookers.cpp)
    constexpr uintptr_t kDetectActorCall = 0x008F60B8;
    constexpr uintptr_t kOnlookerStep = 0x008FFE50;
    constexpr uintptr_t kFightsWith = 0x008BC700;           // Actor::IsInCombatWithActor: is among those their group fights
    constexpr uintptr_t kOnlookerTarget[2] = {0x008FFE80, 0x008FFEF8}, kOnlookerFight = 0x008FFEE0;
    constexpr uintptr_t kCombatPickTarget = 0x00986C60;   // CombatGroup: whom one of its members fights
    constexpr uintptr_t kCombatPickTargetCalls[3] = {0x0097DF08, 0x0097E6B7, 0x0097F510};
    constexpr uintptr_t kCombatGroupAddTarget = 0x00986410;
    constexpr uintptr_t kCombatGroupKnows = 0x00989040;   // how well the group knows where that one is: over 0 is noticed
    // CombatManager::UpdateMainThread deletes the groups for which CombatGroup::IsEmpty says so (combat_group_guard.cpp)
    constexpr uintptr_t kCombatUpdateMainThread = 0x00991600;
    constexpr uintptr_t kCombatGroupIsEmpty = 0x00986C40;
    constexpr uintptr_t kCombatManager = 0x011F1958;         // the game's CombatManager; it begins with its list of groups
    constexpr uintptr_t kCombatInitLoadGame = 0x00982080;    // CombatController::InitLoadGame
    constexpr uintptr_t kCombatDestructor = 0x0097D770;      // CombatController::~CombatController
    constexpr uintptr_t kCombatRemoveTarget = 0x0097F9C0;    // CombatController::RemoveTarget
    constexpr uintptr_t kCombatCreateGroup = 0x00991E80;     // CombatManager::CreateCombatGroup
    constexpr uintptr_t kCombatGroupAddMember = 0x009867D0;
    constexpr uintptr_t kCombatGroupCountAttacker = 0x009874B0;   // CombatGroup::IncrementAttackerCount
    constexpr uintptr_t kCombatGroupRemoveMember = 0x009869A0;   // lab tests only
    constexpr uintptr_t kActorIsTeammate = 0x00566950;
    constexpr uintptr_t kActorKill = 0x0089D900;          // thiscall (killer, damage)
    constexpr uintptr_t kActorDamageValue = 0x00881130;   // thiscall (actor value, change, by whom)
    constexpr uintptr_t kMarkScriptEvent = 0x005AC750;    // cdecl (by whom, extra data, event)
    constexpr uintptr_t kRefGetDistance = 0x005723B0;
    constexpr uintptr_t kDetectionNearPlayerCall = 0x008E4168;
    constexpr uintptr_t kDetectionTargetNearPlayerCall = 0x008E48AD;
    constexpr uintptr_t kScoreWatcherNearPlayerCall = 0x008A0D6C;
    constexpr uintptr_t kScoreTargetNearPlayerCall = 0x008A0D8C;
    constexpr uintptr_t kActorSightTest = 0x0088B880;
    constexpr uintptr_t kTesPickCallSight = 0x0088C16A;
    constexpr uintptr_t kTesPickCallVisible = 0x0088C498;
    constexpr uintptr_t kTesPickPlain = 0x00458420;
    constexpr uintptr_t kCellPick = 0x00553EE0;
    constexpr uintptr_t kFootstepEffectCall = 0x008968B0;
    constexpr uintptr_t kFootstepEffect = 0x008391B0;
    constexpr uintptr_t kActorDetectionScore = 0x008A0D10;
    constexpr uintptr_t kRadioSetOn = 0x008324E0;
    constexpr uintptr_t kRadioSetStation = 0x00832240;
    constexpr uintptr_t kRadioOn = 0x011DD434;
    constexpr uintptr_t kPipboyRadioStation = 0x011DD42C;
    constexpr uintptr_t kActiveRadioStations = 0x011DD554;
    constexpr uintptr_t kActorFaceAnimData = 0x008ADCB0;
    constexpr uintptr_t kSoundHandleSeek = 0x00AD8F70;
    constexpr uintptr_t kDialogueItemFirstResponse = 0x0083C7B0;
    constexpr uintptr_t kDialogueItemNextResponse = 0x0083C7E0;
    constexpr uintptr_t kDialogueItemCurrentResponse = 0x0083C820;
    constexpr uintptr_t kSoundHandleSetEndCallback = 0x00AD8E60;
    constexpr uintptr_t kSpeechEnded = 0x00936A20;
    constexpr uintptr_t kSayEnded = 0x005790F0;
    constexpr uintptr_t kSoundHandleStop = 0x00AD88F0;
    constexpr uintptr_t kSoundHandleIsPlaying = 0x00AD8930;
    constexpr uintptr_t kHudMainMenu = 0x011D96C0;
    constexpr uintptr_t kSettingGeneralSubtitles = 0x011D8928;
    constexpr uintptr_t kSettingDialogueSubtitles = 0x011D8934;
    constexpr uintptr_t kSettingExteriorCellBuffer = 0x011C3C90;
    constexpr uintptr_t kSettingInteriorCellBuffer = 0x011C3E38;
    constexpr uintptr_t kSetActorBaseFlag = 0x0047DD50;
    constexpr uint32_t kRaceFlags = 0x70;
    constexpr uint32_t kRacePlayable = 0x01;
    constexpr uint32_t kRaceChild = 0x04;
    constexpr uintptr_t kRemakeHead = 0x008D3FA0;
    constexpr uintptr_t kLoadFaceGenEgt = 0x011D5AE0;
    constexpr uint32_t kVtblFaceGenNodeBiped = 0x1AC;
    constexpr uintptr_t kSetTimeMultiplier = 0x00AA4DB0;
    constexpr uintptr_t kInMenuMode = 0x00702360;
    constexpr uintptr_t kPauseMenuUp = 0x004A4040;
    constexpr uintptr_t kMenuModeCalls[] = {0x0086E79E, 0x0086EEAF, 0x008898BD, 0x0086A4A1, 0x0086A4DE, 0x0063E0F8,
        0x00837D05, 0x008387C5, 0x0089C6CA, 0x0089C74A, 0x0089CEBA, 0x0089CF56, 0x008A7EA9, 0x008D1AA1};
    constexpr uintptr_t kTimeGlobal = 0x011F6394;
    constexpr uintptr_t kVatsTimeCalls[] = {0x009C7E7D, 0x009C7EA9, 0x009C7EC6, 0x009C852D, 0x009C8565};
    constexpr uintptr_t kVatsTargetFovMin = 0x011CEA44;
    constexpr uintptr_t kDefaultWorldFov = 0x0120315C;
    constexpr uint32_t kSettingValue = 0x04;
    constexpr uintptr_t kVatsPickCameraPath = 0x0058BB50;
    constexpr uintptr_t kVatsPickCameraPathCall = 0x009C7489;
    constexpr uintptr_t kVatsShotStage = 0x009E32D0;
    constexpr uintptr_t kVatsMeleeShotStageCall = 0x009C96E0;
    constexpr uintptr_t kVatsCameraData = 0x011F2250;
    constexpr uint32_t kVatsCameraMode = 0x08;
    constexpr uintptr_t kVatsPlayerDeathPlayback = 0x009CA1F0;
    constexpr uintptr_t kPlayerUpdateDeathPlaybackCall = 0x009438F1;
    constexpr uintptr_t kLevelUpSkillPoints = 0x00648BC0;
    constexpr uintptr_t kLevelUpSkillPointsCall = 0x00784EE3;
    constexpr uintptr_t kLevelUpPerkAlphaPush = 0x00785931;
    constexpr uintptr_t kLevelUpPerkAlpha = 0x007864E0;
    constexpr uintptr_t kLevelUpTextAlphaTrait = 0x011D9FF4;
    constexpr uintptr_t kLevelUpPerkDescribeCall = 0x0078543A;
    constexpr uintptr_t kLevelUpMenu = 0x011D9FDC;
    constexpr uint32_t kLevelUpMenuPage = 0x28;
    constexpr uintptr_t kPerkDescribe = 0x005EBAC0;
    constexpr uintptr_t kMineReactsToTarget = 0x009C3930;
    // Actor::GetFactionFightReaction(other, fromCrime), and what it folds each pair of factions in with (cdecl)
    constexpr uintptr_t kFactionFightReaction = 0x008B87A0, kCombineFightReaction = 0x008B8740;
    constexpr size_t kCombineFightReactionCalls = 4;
    constexpr uintptr_t kMineReactsCall = 0x009C3BD1;
    constexpr uintptr_t kProjectileTurnOff = 0x009C43E0;
    constexpr uintptr_t kPlayerCombatCount = 0x00953C20;
    constexpr uintptr_t kLevelUpCombatCalls[] = {0x0077C58C, 0x0077D6BE};
    constexpr uintptr_t kTakeOffItem = 0x004C0CF0;
    constexpr uintptr_t kRemoveAllTakeOffCall = 0x004CE913;
    // Actor::PickAnimations (0x00895110), looped reload: the weapon's mod check (ItemChange::HasModEffectActive,
    // 0x004BDA70) and GetReloadAnim right after it use the weapon without the null check its other uses have
    constexpr uintptr_t kReloadLoopModCheckCall = 0x008956F0;
    constexpr uintptr_t kItemHasModEffect = 0x004BDA70;
    constexpr uintptr_t kReloadLoopEnd = 0x0089568F;   // the game's own way out: action -1, then the switch's end
    // MiddleHighProcess::ProcessPatrolTravelingToNextRef (0x0092B030): on arrival it uses the patrol point with no null
    // check; the jne before it is the game's way out when the actor hasn't arrived
    constexpr uintptr_t kSwimmerPos = 0x008AE4C0;   // MobileObject::GetPos, for one that swims
    constexpr uint32_t kSwimmerPosSize = 0x160;
    constexpr uintptr_t kSwimTable = 0x011DF7A0;
    constexpr uintptr_t kPatrolNextRefUse = 0x0092B273;
    constexpr uintptr_t kPatrolNotThereYet = 0x0092B25A;
    // TESRegionDataImposter::IsImposterInActiveRegionList: asks the player's cell for its regions without checking that
    // there is a cell (region_guard.cpp), and TESObjectCELL::GetRegionList
    constexpr uintptr_t kImposterInRegion = 0x004F2640;
    constexpr uintptr_t kCellRegionList = 0x00547110;
    // QueuedHelmet::Attach (its one call of BipedAnim::AttachHelmet) and AttachHelmet, which reads the item in the body's
    // slot without asking whether there still is one (helmet_guard.cpp)
    constexpr uintptr_t kQueuedHelmetAttach = 0x0043FB80;
    constexpr uintptr_t kAttachHelmet = 0x004AEB20;
    constexpr uintptr_t kFreeBody = 0x004AAE50;              // BipedAnim::~BipedAnim
    // copying a model's physics body (copy_guard.cpp): hkpRigidBody::setMotionType and its call of
    // hkpWorldOperationUtil::setRigidBodyMotionType; bhkRigidBody::CopyCinfo as bhkRigidBody::CreateCinfo calls it;
    // hkpRigidBody::getCinfo as hkpRigidBody::clone calls it
    constexpr uintptr_t kHkSetMotionType = 0x00CA8420;
    constexpr uintptr_t kSetMotionCall = 0x00CA8478;
    constexpr uintptr_t kSetMotion = 0x00CB6F70;
    constexpr uintptr_t kCopyInfoCall = 0x00C8F643;
    constexpr uintptr_t kCopyInfo = 0x00C8CFD0;
    constexpr uintptr_t kHkBodyClone = 0x00CA90C0;
    constexpr uintptr_t kGetInfoCall = 0x00CA90E1;
    constexpr uintptr_t kGetInfo = 0x00CA8F50;
    // bhkWorld::AddObjectsAndMoveController, NiObject::Clone, bhkRigidBody::CreateClone (body_swap_guard.cpp)
    constexpr uintptr_t kAddObjectsAndMove = 0x00C69960;
    constexpr uintptr_t kNiObjectClone = 0x00A5D2C0;
    constexpr uintptr_t kBodyCreateClone = 0x00C8F400;
    // MiddleHighProcess::SetCurrentWeapon and TESObjectWEAP::QueueFiles (weapon_guard.cpp)
    constexpr uintptr_t kSetCurrentWeapon = 0x0091E100;
    constexpr uintptr_t kQueueWeaponFiles = 0x00525510;   // tests
    // Animation::AnimIdleFree and Animation::ClearGroup (idle_guard.cpp)
    constexpr uintptr_t kAnimIdleFree = 0x00498670;
    constexpr uintptr_t kClearAnimGroup = 0x00496080;
    // TES::AttachModel puts an object's loaded model in the world; TESObjectCELL::CellRefLockEnter and Leave (attach_lock.cpp)
    constexpr uintptr_t kTesAttachModel = 0x00451EF0;
    constexpr uintptr_t kCellRefLockEnter = 0x00541AC0;
    constexpr uintptr_t kCellRefLockLeave = 0x00541AE0;
    // BSSpinLock::Lock and Unlock, and the name TESObjectCELL::CellRefLockEnter gives the first (cell_lock.cpp)
    constexpr uintptr_t kCellRefLockName = 0x0102EAEC;
    constexpr uint32_t kCellVtable = 0x0102E9B4;
    constexpr uintptr_t kSpinLockLock = 0x0040FBF0;
    constexpr uintptr_t kSpinLockUnlock = 0x0040FBA0;
    // ShadowSceneNode's lists of what waits for new light, and where they are emptied (light_queue_guard.cpp)
    constexpr uintptr_t kProcessQueuedLights = 0x00B5FD60;
    constexpr uintptr_t kSetPortalGraph = 0x00B5DDF0;
    constexpr uintptr_t kLightListRemoveAll = 0x00E74D40;
    constexpr uintptr_t kLightListRemoveAllCalls[] = {0x00B5FFC0, 0x00B5FFCB, 0x00B5FFD6, 0x00B5FFDD, 0x00B5FFE8,
        0x00B5DE30, 0x00B5DE3B, 0x00B5DE46, 0x00B5DE51, 0x00B5DE5C};
    constexpr uintptr_t kLightListLock = 0x011F9EC0;          // lab tests only
    constexpr uintptr_t kPhysicsReferenceLock = 0x012681D4;   // lab tests only: the lock is at +18 of what this points at
    // MobileObject::Move (0x0092F260): for an actor that sits or lies it calls bhkCharacterController::MoveImmobile
    // without asking whether there is a controller (move_guard.cpp)
    constexpr uintptr_t kMoveImmobileCall = 0x009303C3;
    constexpr uintptr_t kMoveImmobile = 0x00C70B60;
    constexpr uintptr_t kRemoveCharController = 0x00930810;   // MobileObject::RemoveCharController, lab only
    // ScriptLocals::LoadGame (0x005A9F20) noting a loaded object's script blocks: its call of
    // ScriptRunManager::InitActionList, which uses the main thread's script runner (script_guard.cpp)
    constexpr uintptr_t kLoadGameInitActionList = 0x005AA05A;
    // Script::InitActionList: the same for an object with no saved data; its call is looked for up to Script::Run
    constexpr uintptr_t kScriptInitActionList = 0x005AC190;
    constexpr uintptr_t kScriptRun = 0x005AC1E0;
    constexpr uintptr_t kScriptManagerInitActionList = 0x005E2730;
    constexpr uintptr_t kScriptRunnerConstructor = 0x005E0C60;
    constexpr uintptr_t kScriptRunnerInitActionList = 0x005E1160;
    // ExteriorCellLoader::WaitForTasks (0x005282D0): its call of BSTaskManager::WaitForTask (cell_wait.cpp)
    constexpr uintptr_t kCellWaitCall = 0x0052835B;
    constexpr uintptr_t kWaitForTask = 0x005289B0;
    // ExteriorCellLoaderTask::Run (0x00527CB0), on the loading thread: its call of ExteriorCellLoader::LoadCellData
    constexpr uintptr_t kLoadCellDataCall = 0x00527CC4;
    constexpr uintptr_t kLoadCellData = 0x00528620;
    // BSTaskManager::CancelTask, and BSTask::DecRefCount, which frees the task at 0 (task_cancel.cpp)
    constexpr uintptr_t kCancelTask = 0x0044AC40;
    constexpr uintptr_t kReleaseTask = 0x0044DD60;
    constexpr uintptr_t kModelLoader = 0x011C3B3C;              // the one there is
    // NiUnsharedGeometryGroup::CreateChip and its place in the class's table, the setting that puts buffers in video
    // memory, where a model's streams are set to draw it, and NiMemObject's operator new (vertex_buffers.cpp)
    constexpr uintptr_t kUnsharedCreateChip = 0x00E94E30, kUnsharedCreateChipSlot = 0x010F1008 + 6 * 4;
    constexpr uintptr_t kVideoMemoryPool = 0x0126F0D0;
    constexpr uintptr_t kStreamBuffer = 0x00E813E0;   // in NiD3DShader's stream setup (0x00E812F0), before SetStreamSource
    constexpr uintptr_t kNiNew = 0x00AA13E0;
    // MobileObject::ChangeDialogueAnimation, how far to look in it, and NiObjectNET::GetController (talk_end.cpp)
    constexpr uintptr_t kTalkAnimation = 0x00935D90, kTalkAnimationLook = 0xC0, kGetController = 0x00A5C570;
    // BSTexturePalette: SetTexture up to the next function, the file map's SetAt and Remove, the maps by size, the file
    // map and their lock (texture_table.cpp)
    constexpr uintptr_t kSetTexture = 0x00A61C50, kSetTextureEnd = 0x00A61CD0;
    constexpr uintptr_t kTextureFilesSetAt = 0x00A61610, kTextureFilesRemove = 0x00A61670;
    constexpr uintptr_t kTextureSizes = 0x011F4464, kTextureFiles = 0x011F4468, kTextureLock = 0x011F4480;
    // TES::CleanUpUnusedTextures, the lock NiObjectNET takes for its extra data, the renderer and its lock (purge_guard.cpp)
    constexpr uintptr_t kCleanUpTextures = 0x00452490, kExtraDataLock = 0x011F4380;
    constexpr uintptr_t kRenderer = 0x011C73B4, kRendererLock = 0x180;
    // device_back.cpp: the renderer's IDirect3DDevice9, NiDX9Renderer's recreate, BSOcclusionQuery's constructor and
    // destructor, NiDX9SourceTextureData::LoadFromFilename and that class's texture
    constexpr uintptr_t kRendererDevice = 0x288, kRecreateDevice = 0x00E736B0, kQueryMake = 0x00C4ECF0;
    constexpr uintptr_t kQueryEnd = 0x00C4ED40, kLoadTexture = 0x00E68A80, kTextureDataTexture = 0x64;
    // engine_guards.cpp (Sufficingpit29's bef2f0b). MobileObject::InitHavok (0x00930C70), its use of a slot's clip and
    // the next slot; DetailedActorPathHandler's vtable slot for a deleted reference, its avoid list and Reset;
    // MiddleHighProcess::Update's (0x0091BC60) question for the package's radius
    constexpr uintptr_t kInitHavokClipUse = 0x00930E85;
    constexpr uintptr_t kInitHavokNextSlot = 0x00930E41;
    constexpr uintptr_t kClipModel = 0x009611E0;
    constexpr uintptr_t kPathForgetRefSlot = 0x01092448;
    constexpr uintptr_t kPathForgetRef = 0x009E8690;
    constexpr uintptr_t kPathHandlerReset = 0x009E68C0;
    constexpr uintptr_t kPathAvoidList = 0x58;
    constexpr uintptr_t kListRemove = 0x00905330;
    constexpr uintptr_t kPackageRadiusCall = 0x0091C099;
    constexpr uintptr_t kPackageRadius = 0x00676280;
}

namespace game::mover
{
    constexpr uintptr_t kActorMoverTable = 0x0109223C;
    constexpr uintptr_t kPlayerMoverTable = 0x0109297C;
    constexpr int kSetFlagsSlot = 3;
    constexpr uintptr_t kActorSetFlags = 0x009DE060;
    constexpr uintptr_t kPlayerSetFlags = 0x009EA3E0;
    constexpr int kReleaseFlagsSlot = 4;
    constexpr uintptr_t kReleaseFlags = 0x009DE080;
    constexpr int kResetSlot = 14;
    constexpr uintptr_t kActorReset = 0x009DFB80;
    constexpr int kGetFlagsSlot = 8;
    constexpr uintptr_t kActorGetFlags = 0x009DDB70;
    constexpr uintptr_t kPlayerGetFlags = 0x009185E0;
    constexpr uint32_t kActor = 0x28;
    constexpr uint32_t kAskedFlags = 0x38;
    constexpr uint32_t kFlags = 0x3C;
    constexpr uint32_t kAskedOn = 0x71;
    constexpr uint32_t kPlayerFlags = 0x94;
    // an NPC's walk (walk_guard.cpp)
    constexpr uint32_t kPath = 0x20;
    constexpr uint32_t kPathHandler = 0x24;
    constexpr uint32_t kHandlerPath = 0x0C;   // in the path handler
    constexpr int kClearMovementSlot = 28;    // of the path handler
    constexpr uint32_t kNodeBehind = 0x40;    // 16 bits each
    constexpr uint32_t kNodeAhead = 0x42;
    constexpr uint32_t kMoveState = 0x6C;
    constexpr uintptr_t kEndOfPathCheck = 0x009DC980;   // ActorMover::EndOfCurrentPathCheck
    constexpr uintptr_t kDoStopMoving = 0x009DD150;
}

namespace game::process
{
    constexpr uint32_t kGetAnimDataOffset = 0x1B8;
    constexpr uint32_t kLevel = 0x28;
    constexpr uint32_t kFadeState = 0x3E8;
    constexpr uint32_t kVtblCombatController = 0x428;
    constexpr uint32_t kCombatGroup = 0x80;
    constexpr uint32_t kCombatActor = 0xBC;   // whose combat it is
    constexpr uint32_t kCombatTarget = 0xC0;
    constexpr uint32_t kCombatStopping = 0x125;
    constexpr uint32_t kFadeTeleportOut = 4;
    constexpr uint32_t kCachedValues = 0x2C;
    constexpr uint32_t kCachedWalkSpeed = 0x38;
    constexpr uint32_t kCachedRunSpeed = 0x3C;
    constexpr uint32_t kCachedFlags = 0x44;
    constexpr uint32_t kAnimActor = 0x04;
    constexpr uint32_t kAnimGroupIds = 0x4C;
    constexpr uint32_t kAnimIdle = 0x124;
    constexpr uint32_t kIdleForm = 0x2C;
    constexpr uint32_t kIdleActor = 0x34;
    constexpr uint32_t kAnimSequences = 0xE0;
    constexpr uint32_t kSequenceName = 0x08;
    constexpr int kWeaponLayer = 4;
    constexpr uint32_t kAnimController = 0xD8;
    constexpr uint32_t kControllerSequences = 0x38;
    constexpr uint32_t kControllerSequenceSlots = 0x3E;
    constexpr uint32_t kSequenceState = 0x44;
    constexpr uint32_t kSequenceCycle = 0x24;
    constexpr uint32_t kSequenceDeactivate = 0x8C;
    constexpr int kAnimLayers = 8;
    constexpr uint32_t kManagerObjects = 0x08;
    constexpr uint32_t kManagerCapacity = 0x0C;
    constexpr uint32_t kManagerObjectCount = 0x0E;
    constexpr uint32_t kManagerBegin = 0x14;
    constexpr uint32_t kManagerEnd = 0x24;
}

namespace game::opcodes
{
    constexpr uint16_t kOpensScreen[] = {
        0x1056,
        0x10D9,
        0x10DA,
        0x10DC,
        0x1173,
        0x1179,
        0x117A,
        0x1197,
        0x11C8,
        0x11D3,
        0x11E3,
        0x11E8,
        0x11F1,
        0x11F2,
        0x1244,
        0x1247,
        0x1250,
        0x1251,
        0x1253,
        0x1255,
        0x125A,
        0x1268,
        0x1279,
    };
    constexpr uint16_t kStartConversation = 0x1056;
    constexpr uint16_t kOpensScreenToo[] = {
        0x1055,
        0x1178,
        0x1185,
        0x11B2,
        0x11EE,
        0x1245,
        0x1252,
        0x1254,
        0x1256,
    };
    constexpr uint16_t kOnReference = 0x1C;
}

namespace game::ids
{
    constexpr uint32_t kDefaultFollowPlayerClose = 0x00119230;
    constexpr uint32_t kBennyIntroQuest = 0x00102037, kTutorialQuest = 0x00104C1C, kSunnyQuest = 0x0010A214, kReviseQuest = 0x0011649E;
    // "There is no way back": Mr. House, Yes Man, Caesar's Legion, the NCR
    constexpr uint32_t kFinalBattleMessages[] = {0x00171DC1, 0x00171DC2, 0x00171DC3, 0x00171DC4};
    constexpr uint32_t kDocsDoor = 0x00103E61, kReviseActivator = 0x001164A3;
    constexpr uint32_t kPipBoy = 0x00015038, kPipBoyGlove = 0x00025B83, kVaultSuit21 = 0x00104184,
        kCourierNote = 0x00105BCD;
    constexpr uint32_t kTutorialFades[] = {0x00120E95, 0x00120E96, 0x0016A8A2, 0x0016A8A3, 0x000AC03C, 0x0011E6E1};
    struct DlcPopups { const char* file; uint32_t broadcast, loaded; };
    constexpr DlcPopups kDlcPopups[] = {{"DeadMoney.esm", 0x0062B2, 0x00F41E}, {"HonestHearts.esm", 0x008A33, 0x008A34},
        {"OldWorldBlues.esm", 0x002FD3, 0x002FD1}, {"LonesomeRoad.esm", 0x003605, 0x003606},
        {"GunRunnersArsenal.esm", 0x00093E, 0x00093D}};
    constexpr uint32_t kPackPopups[] = {0x00174777, 0x00174776, 0x001674D2, 0x00174775};
    constexpr uint32_t kPackScripts[] = {0x00172A27, 0x00172A24, 0x00172A26, 0x00172A25};
    constexpr uint32_t kCaps = 0x0000000F, kLockpick = 0x0000000A,
        k9mmPistol = 0x000E3982, k9mmAmmo = 0x00096BDF, kLaserPistol = 0x000301D3, kEnergyCells = 0x00029377,
        kDynamite = 0x000E39AD, kStraightRazor = 0x000F52B5, kBoxingGloves = 0x00107234;
    constexpr uint32_t kPlayerRef = 0x00000014;
    constexpr uint32_t kPlayerBase = 0x00000007;
    constexpr uint32_t kStandInBase = 0x00120EB1;
    constexpr uint32_t kIntroQuest = 0x00104C1C;
    constexpr uint32_t kPlayerFaction = 0x0001B2A4;
    constexpr uint32_t kStoryBrotherhood = 0x00132F36, kStoryKhans = 0x00132F37;   // 1: joined the NCR
    constexpr uint32_t kFortuneFinderOdds = 0x000645CC;
    constexpr uint32_t kFortuneFinderChangeOdds = 0x000645CE;
    constexpr uint32_t kScroungerOdds = 0x000645CD;
    constexpr float kOddsFileValue = 100;
    constexpr float kFortuneFinderValue = 90;
    constexpr float kScroungerValue = 25;
    constexpr uint32_t kThemsGoodEatinListLocal = 0x0098C8;
    constexpr uint32_t kCertifiedTechListLocal = 0x00C42D;
    constexpr uint32_t kDocMitchellHouse = 0x00103DF9;
    constexpr uint32_t kLvlPowderGanger = 0x0015F315;
    constexpr uint32_t kStimpak = 0x00015169;
    constexpr uint32_t kSuperStimpak = 0x000CCEF2;
    constexpr uint32_t k9mmPistolWeapon = 0x000E3778;
    constexpr uint32_t kGameYear = 0x00000035;
    constexpr uint32_t kGameMonth = 0x00000036;
    constexpr uint32_t kGameDay = 0x00000037;
    constexpr uint32_t kGameHour = 0x00000038;
    constexpr uint32_t kGameDaysPassed = 0x00000039;
    constexpr uint32_t kPickpocketTopic = 0x000000E3;   // what the victim of a caught thief says
}

namespace game::layout
{
    constexpr uint8_t kExtraLeveledCreature = 0x2E;
    constexpr uint8_t kExtraGhost = 0x1F;
    constexpr uint32_t kLeveledBaseForm = 0x0C;
    constexpr uint32_t kLeveledActorBase = 0x10;
    constexpr uint8_t kExtraLock = 0x2A;
    constexpr uint8_t kExtraTeleport = 0x2B;
    constexpr uint8_t kExtraScript = 0x0D;
    constexpr uint32_t kExtraScriptScript = 0x0C;
    constexpr uint32_t kExtraScriptEventList = 0x10;
    constexpr uint8_t kExtraMerchantContainer = 0x3C;
    constexpr uint32_t kMerchantContainerRef = 0x0C;
    constexpr uint32_t kLockData = 0x0C;
    constexpr uint32_t kLockLevel = 0x00;
    constexpr uint32_t kLockKey = 0x04;
    constexpr uint32_t kLockFlags = 0x08;
    constexpr uint8_t kLockLocked = 0x01;
    constexpr uint32_t kLockPicked = 0x10;   // times picked: the lockpicking screen pays XP only while it is 0
    constexpr uintptr_t kTesSingleton = 0x011DEA10;
    // TESObjectREFR::MoveRefToNewSpace(reference, indoor cell or null, world): out of its cell, into the one at its position
    constexpr uintptr_t kMoveRefToNewSpace = 0x00573800;
    constexpr uint32_t kTesImageSpaces = 0x6C;    // the screen effects active now (a list)
    constexpr uint32_t kSkyImageSpaces = 0x11C;   // four of them, the weather's own
    constexpr uint32_t kTesGridCells = 0x08;
    constexpr uint32_t kGridSize = 0x0C;
    constexpr uint32_t kGridCellArray = 0x10;
    constexpr uint32_t kCellWorldSpace = 0xC0;
    constexpr uint32_t kWorldPersistentCell = 0x34;
    constexpr uint32_t kTesSceneRoot = 0x0C;
    constexpr uintptr_t kTesFillGridSlot = 0x00451A50;
    constexpr uintptr_t kTesFillGridSlotCall = 0x00453121;
    constexpr uint32_t kTesExteriorBuffer = 0x3C;
    constexpr uint32_t kTesInteriorBuffer = 0x38;
    // TES::ClearOldestBufferedCell: unloads one cell of the buffers that isn't attached, as the game does when it
    // runs short of memory (MemoryManager::ProcessMemoryProblem); false: none to unload
    constexpr uintptr_t kTesClearOldestBufferedCell = 0x00453A80;
    // How the game frees what it keeps loaded unused (PurgeCellBuffers and the like): begin (loading paused, renderer
    // locked), free, end
    constexpr uintptr_t kMemoryFreeBegin = 0x00878160;
    constexpr uintptr_t kMemoryFreeEnd = 0x00878200;
    constexpr uintptr_t kFreeUnusedModels = 0x00878250;
    // ModelLoader::ClearUnusedModels, called by it: goes through the two model maps until their iterator is finished
    constexpr uintptr_t kClearUnusedModels = 0x00448620;
    constexpr uintptr_t kClearUnusedModelsEnd = 0x00448A00;
    constexpr uintptr_t kModelMapFinished = 0x006EBDE0;
    // What else these three do, each by one call: menus let go of their textures (begin); two lists of things to delete
    // are emptied, unused faces and trees go (free); unused strings go, the small-block pools are sorted and their empty
    // pages given back, which frees no address space (end)
    constexpr uintptr_t kMenusReleaseTextures = 0x00703980;
    constexpr uintptr_t kGarbageCollectorClearAll = 0x00868D70;
    constexpr uintptr_t kGarbageCollectorEnter = 0x00867F50;    // its lock: (who, wait)
    constexpr uintptr_t kGarbageCollectorLeave = 0x00867F80;    // (1), as GarbageCollector::Update does
    constexpr uintptr_t kGarbageNavMeshes = 0x011DE924;         // the navmeshes it will let go of, a few a frame
    constexpr uintptr_t kGarbageNavMeshesNext = 0x011DE898;     // and those that go in that list once it's empty
    // Its lists of what NPCs left behind: animations, bodies (BipedAnim), models. In ClearAll (body_guard.cpp): the call
    // that asks whether the models' list is in use, and the one that tries the model loader's lock for the bodies
    constexpr uintptr_t kGarbageAnimations = 0x011DE808;
    constexpr uintptr_t kGarbageBodies = 0x011DE910;
    constexpr uintptr_t kGarbageModels = 0x011DE888;
    constexpr uint32_t kGarbageListCount = 0x0A;                // 16 bits
    constexpr uintptr_t kGarbageListHeld = 0x00869180;          // (lists)
    constexpr uintptr_t kModelLoaderTryLock = 0x00868250;
    constexpr uintptr_t kClearAllLocksBodies = 0x00868ED4;      // tests
    constexpr uintptr_t kClearAllAsksModels = 0x00868F5B;
    constexpr uintptr_t kNavMeshListCount = 0x0044DDC0;
    constexpr uintptr_t kNavMeshListAt = 0x00877A30;
    constexpr uintptr_t kNavMeshListRemove = 0x006BF8F0;        // (index, 1)
    constexpr uintptr_t kNavMeshListMove = 0x00869510;          // (from, to): adds, and leaves from as it is
    constexpr uintptr_t kNavMeshListClear = 0x008454F0;         // (1)
    constexpr uint32_t kNavMeshReferences = 0x1C;               // a NavMesh's NiRefObject
    constexpr uintptr_t kReferenceDrop = 0x00401970;            // NiRefObject::DecRefCount
    constexpr uintptr_t kObjectGarbageClearAll = 0x00C459D0;
    constexpr uintptr_t kFacesClearModels = 0x00651E30;
    constexpr uintptr_t kFacesClearTextures = 0x00651F40;
    constexpr uintptr_t kStringsFreeUnused = 0x00A5B460;
    constexpr uintptr_t kPoolsFreeUnusedPages = 0x00AA7030;
    constexpr uintptr_t kTesPurgeUnusedTextures = 0x00452490;
    // TESDataHandler::UnloadCell: every way the game unloads a cell ends here, and frees an outdoor one. The
    // destructor also runs for a whole worldspace thrown away at once
    constexpr uintptr_t kDataHandlerDeleteCell = 0x00462290;
    constexpr uintptr_t kCellDestructor = 0x00541810;
    constexpr uint32_t kTesGridCentre = 0x24;
    constexpr uint32_t kTesWorldSpace = 0x88;
    constexpr uint32_t kTesAttachedList = 0x8C;
    // TESWorldSpace::GetCellFromCellCoord only looks; LoadCell reads a cell that isn't in memory from the game's files
    constexpr uintptr_t kWorldSpaceCellAt = 0x005875A0;
    constexpr uintptr_t kWorldSpaceLoadCell = 0x00585B30;
    constexpr uintptr_t kDataHandlerGetOrCreateCell = 0x00461C20;
    constexpr uintptr_t kWorldSpaceAddCellRefs = 0x00588150;
    constexpr uintptr_t kCellSetFlag10 = 0x00551440;
    constexpr uintptr_t kCellState = 0x00450FD0;
    constexpr uintptr_t kCellAttachStart = 0x00552970;
    constexpr uintptr_t kCellAttachFinish = 0x0054BCF0;
    constexpr uintptr_t kCellDetach = 0x00552BD0;
    constexpr uint32_t kCellLock = 0x80;   // the owner's thread id, then how often it is taken
    // the game's scene (ShadowSceneNode 0, NiAdditionalGeometryData::GetShadowSceneNodeForIndex 0x450B80): its
    // portal graph (ShadowSceneNode::QPortalGraph 0x454B30) and its light list's count (lLightList: head, tail,
    // count); a cell's portal graph (TESObjectCELL::GetPortalGraph 0x9D9F20); TESObjectCELL::AttachLights
    constexpr uintptr_t kShadowSceneNodes = 0x011F91C8;
    constexpr uint32_t kScenePortalGraph = 0x1E0;
    constexpr uint32_t kSceneLightCount = 0xBC;
    constexpr uint32_t kCellPortalGraph = 0xD4;
    constexpr uintptr_t kCellAttachLights = 0x0054BA80;
    // TESForm::RemoveFromDataStructures, called as a reference goes to the GarbageCollector and from ~TESForm. In it: the
    // removal from the map of all forms, and the return of an ID made in play. Both go by the ID.
    constexpr uintptr_t kFormRemoveFromLists = 0x00483C70;
    constexpr uintptr_t kFormRemoveMapCall = 0x00483CA3;
    constexpr uintptr_t kFormRemoveFreeIdCall = 0x00483D12;
    constexpr uintptr_t kGetFormByNumericId = 0x004839C0;
    constexpr uintptr_t kSceneSetPortalGraph = 0x00B5DDF0;   // ShadowSceneNode::SetPortalGraph, called by kCellAttachStart
    constexpr uintptr_t kNodeChildAtChecked = 0x0045BC00;
    constexpr uintptr_t kNodeChildCount = 0x0043B480;   // NiNode::GetArrayCount
    // TES::SetHideLandBlendPassForGridCell, SetHideLandNormalMapForGridCell and ResetAllMultiBoundNodes, and where
    // each one ends at the latest (the scan stops at the end padding)
    constexpr uintptr_t kTesHideLandBlendPass = 0x0045C8D0;
    constexpr uintptr_t kTesHideLandNormalMap = 0x0045C9E0;
    constexpr uintptr_t kTesHideLandNormalMapEnd = 0x0045CB00;
    constexpr uintptr_t kTesResetAllMultiBoundNodes = 0x0045BC80;
    constexpr uintptr_t kTesResetAllMultiBoundNodesEnd = 0x0045C620;
    // TESObjectCELL::AttachReference3D, TESWaterSystem::AddPlaceableWater(ref) and its removal; the system's list of
    // water surfaces (planes) and each one's list of references (lists: head, tail, count; item: next, previous, data)
    constexpr uintptr_t kCellAttachReference3D = 0x00548880;
    constexpr uintptr_t kWaterAddPlaced = 0x004E46B0;
    constexpr uintptr_t kWaterRemovePlaced = 0x004E52F0;
    constexpr uint32_t kWaterSurfaces = 0x3C;
    constexpr uint32_t kWaterSurfaceRefs = 0x24;
    // TESObjectCELL::Get3D: null without one. Not Load3D (0x00545CF0), which makes one: a cell that has its 3D before its
    // saved data is read never gets that data's second step (dev/half_loaded.h)
    constexpr uintptr_t kCellNode = 0x00545CB0;
    constexpr uintptr_t kCellLoad3D = 0x00545CF0;
    constexpr uintptr_t kNodeAfterAttach = 0x00A5A040;
    constexpr uintptr_t kNodeIsUpdated = 0x00453470;
    constexpr uintptr_t kUpdateDataMake = 0x0043D410;
    constexpr uint32_t kPlayerCombatGroup = 0xD64;
    constexpr uint32_t kBodySlots = 0x2C;      // BipedAnim: 20 slots, each begins with the item worn there
    constexpr uint32_t kBodySlotSize = 0x10;
    constexpr uint32_t kBodyActor = 0x2B0;     // the NPC whose body it is
    constexpr uintptr_t kTesAddCellToBuffer = 0x00454B90;
    constexpr uintptr_t kTesIsBuffered = 0x00453490;
    constexpr uintptr_t kCellAttachModelsBufferedCall = 0x0054BD32;   // in kCellAttachFinish
    constexpr uint32_t kPortalGraphOccluders = 0x8;   // BSPortalGraph: its list of occlusion planes, first node
    constexpr uint32_t kVtblOcclusionPlane = 0x0101E794;
    constexpr uintptr_t kTesRunScripts = 0x00455490;            // the quests' scripts, then the objects' in our cells
    constexpr uintptr_t kReloadGridRunScriptsCall = 0x004514CA; // TES::ReloadGridCells' call of it
    constexpr uintptr_t kTesAddToExteriorBuffer = 0x00454E70;   // called by the one above for an outdoor cell
    constexpr uintptr_t kListPushFront = 0x005AE3D0;
    constexpr uintptr_t kOutdoorHavokWorld = 0x00451010;
    // the physics world covers a limited area that moves with the player (bhkWorldM::CheckForMove); its origin, the
    // Havok world's island of fixed bodies, an island's bodies (array, count), and a rigid body's position
    constexpr uint32_t kHavokOrigin = 0x60;
    constexpr uint32_t kHkWorldFixedIsland = 0x20;
    constexpr uint32_t kHkIslandBodies = 0x48;
    constexpr uint32_t kHkBodyPosition = 0x120;
    constexpr uint32_t kHkBodyCollidable = 0x10;
    constexpr uintptr_t kFindCollidableRef = 0x0062B4E0;    // TESHavokUtilities::FindCollidableRef: whose body this is
    // LoadedAreaBound::WarpActor and the body's (a whole ragdoll at once), and their calls, in LoadedAreaBound's Update,
    // CheckPhantomsOutsideAABB and SetBodiesMotionOutsideAABB
    constexpr uintptr_t kWarpActor = 0x006295E0;
    constexpr uintptr_t kWarpActorCalls[] = {0x006274C8, 0x00628F08};
    constexpr uintptr_t kWarpBody = 0x00628F90;
    constexpr uintptr_t kWarpBodyCalls[] = {0x00627730, 0x00628BA5};
    // hkpRigidBody::updateBroadphaseAndResetCollisionInformationOfWarpedBody
    constexpr uintptr_t kHkBodyRefresh = 0x00CA8700;
    // MobileObject::GetCharController, and in that controller the height the actor's fall began (0: none), from which
    // the game reckons the damage on landing (bhkCharacterController::GetFallDistance)
    constexpr uintptr_t kGetCharController = 0x009306D0;
    constexpr uint32_t kFallStartHeight = 0x544;
    // tests: the controller's state (0 on the ground, 1 jumping, 2 in the air), whether it has just landed
    // (QHitDamage), and how far it has fallen; facts from the same source
    constexpr uintptr_t kControllerState = 0x005C0880;
    constexpr uintptr_t kControllerLanded = 0x0087CEE0;
    constexpr uintptr_t kControllerFallen = 0x00C70550;
    constexpr uintptr_t kHavokPick = 0x00C696D0;        // bhkWorld::PickObject: a ray cast in that physics world
    constexpr uintptr_t kNavMeshHeight = 0x006D97B0;    // Pathing::GetNavMeshZForLocation(location, cell, worldspace, height)
    constexpr uintptr_t kMoveNavMeshHeightCall = 0x0092F9B7;   // MobileObject::Move's call of it
    constexpr uintptr_t kMoveFarSettingCall = 0x0092F84E;      // its call for the distance from which it uses that
    constexpr uintptr_t kCellLandHeight = 0x005547C0;   // TESObjectCELL::GetLandHeight
    constexpr uintptr_t kTesLandHeight = 0x004572E0;    // TES::GetLandHeight: the same, in the world the player is in
    constexpr uintptr_t kMobileMove = 0x0092F260;       // MobileObject::Move
    constexpr uintptr_t kHavokBeforeAttach = 0x00C66300;
    constexpr uintptr_t kHavokAfterAttach = 0x00C6B540;
    constexpr uintptr_t kCellLoadRefs = 0x00550340;
    constexpr uintptr_t kTesEnterInterior = 0x00453DC0;
    constexpr uintptr_t kTesEnterInteriorCalls[] = {0x00455ED3, 0x0093C3D4, 0x0087709C};
    constexpr uintptr_t kCellHavokWorld = 0x004543C0;   // TESObjectCELL::GetbhkWorld
    constexpr uintptr_t kCreateHavokWorld = 0x00554010;   // TESObjectCELL::CreateWorld(centre)
    constexpr uintptr_t kPhysicsMarker = 0x011AFE64;     // float: how far a physics world goes this frame (SetDeltaTime)
    constexpr uintptr_t kPhysicsDelta = 0x011AFE68;      // float: the frame's time; at 0 no physics world is stepped
    constexpr uintptr_t kPhysicsAdded = 0x012677A2;   // a physics world has added waiting bodies this frame: one share a frame
    constexpr uintptr_t kPhysicsStep = 0x01267B38;       // float: one step at normal speed
    constexpr uintptr_t kWorldSpeed = 0x011AC3A0;        // float: the time multiplier
    constexpr uintptr_t kStepHavokWorld = 0x00C6AE70;     // bhkWorld::Update (found by Sufficingpit29, NewVegasCoop #13)
    constexpr uint32_t kCellLand = 0x4C;
    constexpr uint32_t kLandCell = 0x20;
    constexpr uint32_t kLandLoaded = 0x28;   // TESObjectLAND::LoadedLandData; its first field holds the quads' 3D
    constexpr uintptr_t kLandLoadVertices = 0x00535B90;
    constexpr uintptr_t kLandUpdateMesh = 0x0053A090;
    constexpr uintptr_t kLandAttach3D = 0x005374F0;
    constexpr uintptr_t kCellSetupMopp = 0x005535F0;
    constexpr uintptr_t kCellGetMopp = 0x00537B30;
    constexpr uintptr_t kMoppCreated = 0x00622470;
    constexpr uint32_t kMoppBodies = 0x0C;      // CellMopp's NiTArray of bhkRigidBody: its items, then its count
    constexpr uint32_t kMoppBodyCount = 0x12;
    constexpr uint32_t kHavokObject = 0x08;     // bhkRefObject: the Havok object
    constexpr uint32_t kHkWorldObjectWorld = 0x08;
    constexpr uint32_t kCellFlags = 0x24;
    constexpr uint32_t kCellStateByte = 0x26;
    constexpr uint32_t kNiFlags = 0x30;
    constexpr uint8_t kFormTypeArmor = 0x18;
    constexpr uint8_t kFormTypeAlchemy = 0x2F;
    constexpr uint8_t kFormTypeLevItem = 0x34;
    constexpr uint32_t kArmorBipedFlags = 0x78;
    constexpr uint32_t kArmorMedium = 0x08;
    constexpr uint32_t kArmorHeavy = 0x80;
    constexpr uint32_t kArmorRating = 0x178;
    constexpr uint32_t kAlchFlags = 0xBC;
    constexpr uint8_t kAlchFood = 0x02;
    constexpr uint8_t kAlchMedicine = 0x04;
    constexpr uint32_t kLevListEntries = 0x34;
    constexpr uint32_t kLevListChanceNone = 0x3C;
    constexpr uint8_t kFormTypeAmmo = 0x29;
    constexpr uint8_t kFormTypeWeapon = 0x28;
    constexpr uint8_t kFormTypeWeaponMod = 0x67;
    constexpr uint32_t kAmmoValue = 0x7C;
    constexpr uint32_t kLevEntryCount = 0x04;
    constexpr uint32_t kLevListGlobal = 0x40;
    constexpr uint8_t kFormTypeContainer = 0x1B;
    constexpr uint8_t kFormTypeNpc = 0x2A;
    constexpr uint8_t kFormTypeCreature = 0x2B;
    constexpr uint32_t kContainerItemsOfBox = 0x34;
    constexpr uint32_t kContainerItemsOfActor = 0x68;
    constexpr uint8_t kFormTypeCombatStyle = 0x4A;
    constexpr uint32_t kStyleCoverRadius = 0x18;
    constexpr uint32_t kStyleTakeCover = 0x1C;
    constexpr uint32_t kStyleSideStep = 0x59;
    constexpr uint32_t kStyleFlags = 0xA8;
    constexpr uint16_t kStyleFleeWhenHurt = 0x04;
    constexpr uint32_t kPackageTarget = 0x30;
    constexpr uint32_t kIdleChildren = 0x40;
    constexpr uint32_t kNodeWorldRotate = 0x68;
    constexpr uint32_t kNodeWorldTranslate = 0x8C;
    constexpr uint32_t kNodeWorldBound = 0x20;
    constexpr uint32_t kRefPersistent = 0x400;
    constexpr uint32_t kRefDeleted = 0x20;
    constexpr uint32_t kRefDisabled = 0x800;
    constexpr uint32_t kRefDestroyed = 0x00800000;
    constexpr uint32_t kRefDestructible = 0x01000000;
    constexpr uint32_t kMenuTerminal = 0xA8;
    constexpr uint32_t kMenuTerminalRef = 0xAC;
    constexpr uint32_t kTerminalEntries = 0x98;
    constexpr uint32_t kTerminalEntryText = 0x00;
    constexpr uint32_t kActivatorDestructible = 0x68;
    constexpr uint32_t kDestructibleData = 0x04;
    constexpr uint32_t kDestructibleHealth = 0x00;
    constexpr uint32_t kDestructibleStageCount = 0x04;
    constexpr uint32_t kDestructibleStages = 0x08;
    constexpr uint32_t kStageSelfDamage = 0x04;
    constexpr uint8_t kExtraObjectHealth = 0x56;
    constexpr uint32_t kObjectHealthValue = 0x0C;
    constexpr uint8_t kExtraEnableStateParent = 0x37;
    constexpr uint8_t kExtraFollower = 0x1D;
    constexpr uint32_t kEnableParentRef = 0x0C;
    constexpr uint32_t kEnableParentFlags = 0x10;   // bit 0: on when the parent is off, and off when it is on
    constexpr uint32_t kProjFlags = 0xC8;
    constexpr uint32_t kProjTurnedOff = 0x200;
    constexpr uint16_t kMineBaseMask = 0x426, kMineBaseFlags = 0x26;
    constexpr uint32_t kContainerMenuRef = 0x74;
    constexpr uint32_t kContainerMenuOurs = 0x98, kContainerMenuTheirs = 0xC8;   // its two lists, and the one in use
    constexpr uint32_t kContainerMenuCurrent = 0xF8;
    constexpr uint32_t kBarterMenuMerchant = 0x80;
    constexpr uint32_t kInterfaceMenuRoot = 0x9C;
    constexpr uint32_t kTileFirstChild = 0x04, kTileName = 0x20, kTileNode = 0x2C;
    constexpr uint32_t kChildNodeNext = 0x00, kChildNodeTile = 0x08;
    constexpr uint32_t kNiLocalTranslate = 0x58, kNiLocalScale = 0x64;
    constexpr uint32_t kNiNodeChildren = 0xA0, kNiNodeChildSlots = 0xA6;
    constexpr uint32_t kHudPromptRef = 0x1B8;
    constexpr uint32_t kHudPromptTiles[] = {0x9C, 0xA8, 0xAC, 0xB0};
    constexpr uint32_t kTileVisible = 0xFA3;
    constexpr uint32_t kDialogMenuPartner = 0x80;
    constexpr uint32_t kDialogMenuState = 0x28, kDialogMenuGoodbye = 0x2C, kDialogMenuService = 0x138;
    constexpr uint32_t kDialogLoadSpeech = 1, kDialogIdle = 2;   // states
    constexpr uint32_t kDialogForceGoodbye = 2;
    constexpr uint32_t kSpeakingDone = 0x7C;
    constexpr uint32_t kTopicInfoFlags = 0x25, kTopicInfoTopics = 0x30;
    constexpr uint8_t kTopicInfoGoodbye = 1, kTopicInfoSayOnce = 4;
    constexpr uint32_t kDialogMenuTopicNode = 0x70;
    constexpr uint32_t kMenuTopicResponses = 0x0C;
    constexpr uint32_t kMenuTopicInfo = 0x18;
    constexpr uint32_t kMenuTopicResponseNode = 0x20;
    constexpr uint32_t kMenuTopicTopic = 0x1C;
    constexpr uint32_t kResponseNumber = 0x28;
    constexpr uint32_t kIsTalking = 0x7D;
    constexpr uint32_t kDialogueItemInfo = 0x0C;
    constexpr uint32_t kActorProcess = 0x68;
    constexpr uint32_t kProcessFaceAnimData = 0x178;
    constexpr uint32_t kPlayerWaitHours = 0x654;
    constexpr uint32_t kPlayerWaitSleeping = 0x658;
    constexpr uint32_t kHudSubtitles = 0x198;
    constexpr uint32_t kHudSubtitleShown = 0x1A8;
    constexpr uint32_t kSubtitleShowFor = 0x108;
    constexpr uint8_t kExtraCount = 0x24;
    constexpr uint32_t kCountValue = 0x0C;
    constexpr uint8_t kExtraWeaponModFlags = 0x8D;
    constexpr uint32_t kWeaponModFlagsValue = 0x0C;
    constexpr uint32_t kExtraWeaponModFlagsSize = 0x10;
    constexpr uintptr_t kVtblExtraWeaponModFlags = 0x010159A4;
    constexpr uint32_t kWeaponMods = 0x350;
    constexpr uint32_t kDataHandlerWorldSpaces = 0x10;
    constexpr uint32_t kWorldSpaceCell = 0x34;
    constexpr uint32_t kCellObjects = 0xAC;
    constexpr uint32_t kPlayerDisabledControls = 0x680;
    constexpr uint32_t kActorKiller = 0xC0;
    constexpr uint8_t kExtraMapMarker = 0x2C;
    constexpr uint32_t kMapMarkerData = 0x0C;
    constexpr uint32_t kMarkerName = 0x04;
    constexpr uint32_t kMarkerFlags = 0x0C;
    constexpr uint8_t kMarkerCanTravel = 2;
    constexpr uint32_t kDataHandlerQuests = 0x118;
    constexpr uint32_t kQuestFlags = 0x3C;
    constexpr uint32_t kQuestDelay = 0x40;
    constexpr uint32_t kQuestStages = 0x44;
    constexpr uint32_t kQuestObjectives = 0x4C;
    constexpr uint32_t kQuestCurrentStage = 0x60;
    constexpr uint32_t kQuestEditorId = 0x64;
    constexpr uint32_t kStageId = 0x00;
    constexpr uint32_t kStageDone = 0x01;
    constexpr uint32_t kObjectiveId = 0x04;
    constexpr uint32_t kObjectiveStatus = 0x20;
    constexpr uint32_t kPlayerActiveQuest = 0x6B8;
    constexpr uint32_t kPlayerNotes = 0x5E4;
    constexpr uint32_t kQuestItem = 0x400;   // a flag of the item's form
    constexpr uint32_t kPlayerObjectives = 0x6BC;
    constexpr uint32_t kPlayerTargets = 0x6C4;
    constexpr uint32_t kQuestScript = 0x1C;
    constexpr uint32_t kDataHandlerReputations = 0x90;
    constexpr uint32_t kDataHandlerModCount = 0x218;
    constexpr uint32_t kDataHandlerMods = 0x21C;
    constexpr uint32_t kModFileName = 0x20;
    constexpr uint32_t kReputationName = 0x1C;
    constexpr uint32_t kReputationFame = 0x44;
    constexpr uint32_t kReputationInfamy = 0x48;
    constexpr uint32_t kQuestName = 0x34;
    constexpr uint32_t kQuestLocals = 0x5C;
    constexpr uint32_t kLocalsScript = 0x00, kLocalsVars = 0x0C;
    constexpr uint32_t kVarId = 0x00;
    constexpr uint32_t kVarValue = 0x08;
    constexpr uint8_t kQuestCompleted = 0x02;
    constexpr uint32_t kActorBaseEssential = 1u << 1;
    constexpr uint32_t kLifeStateDying = 1;
    constexpr uint32_t kLifeStateDead = 2;
    constexpr uint32_t kLifeStateUnconscious = 3;
    constexpr uint32_t kLifeStateEssentialDown = 6;
    constexpr int kControlActivate = 5;
    constexpr int kControlAttack = 4, kControlAimBlock = 6, kControlReadyItem = 7, kControlRun = 9,
        kControlAlwaysRun = 0x0A, kControlJump = 0x0C, kControlVats = 0x10, kControlGrab = 0x1B;
    constexpr uint32_t kPlayerAlwaysRun = 0x651;
    constexpr uint32_t kPlayerKillCamMode = 0x7C0;
}

namespace game::steamslots
{
    constexpr int kClientUser = 5, kClientFriends = 8, kClientNetworking = 17;
    constexpr const char* kUserVersion = "SteamUser013";
    constexpr int kUserSteamId = 2;
    constexpr const char* kVoiceUserVersion = "SteamUser021";
    constexpr int kVoiceStart = 7, kVoiceStop = 8, kVoiceAvailable = 9, kVoiceGet = 10, kVoiceDecompress = 11;
    constexpr const char* kNetworkingVersion = "SteamNetworking006";
    constexpr int kSend = 0, kAvailable = 1, kRead = 2, kAccept = 3, kClose = 4, kAllowRelay = 7;
    constexpr const char* kFriendsVersion = "SteamFriends018";
    constexpr int kPersonaName = 0, kFriendCount = 2, kFriendByIndex = 3, kRelationship = 4, kFriendName = 6,
        kFriendGame = 7, kSetPresence = 41, kClearPresence = 42, kFriendPresence = 43;
    constexpr int kSessionRequest = 1202, kConnectFail = 1203;
    constexpr uint32_t kNewVegasAppId = 22380;
}
