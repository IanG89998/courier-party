// New Vegas Co-op by Zyrcxies (https://github.com/Zyrcxies/NewVegasCoop). Reusing this code? See LICENSE: credit and the same license are required.

#pragma once

#include "coop/given_rounds.h"
#include "coop/health_bar.h"
#include "coop/searches.h"
#include "coop/replayed_lines.h"
#include "coop/smoothing.h"
#include "coop/ping.h"
#include "coop/chat_history.h"
#include "coop/talk_log.h"
#include "net/protocol.h"

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

struct NVSEInterface;
class TESForm;
class TESObjectREFR;

namespace coop { struct Balance; }

namespace game
{
    bool Init(const NVSEInterface* nvse);
    bool ListenForHits();
    bool ListenForEnables();
    bool CompileScripts();

    TESObjectREFR* Player();
    TESForm* LookupForm(uint32_t formId);
    TESObjectREFR* LookupRef(uint32_t refId);
    uint32_t RefId(const TESObjectREFR* ref);
    bool GetPose(const TESObjectREFR* ref, coop::Pose& out);

    uint8_t StanceFlags(TESObjectREFR* ref);
    void Stance(TESObjectREFR* ref, uint8_t& flags, int& sitting);
    std::vector<uint32_t> PlayerGear();
    std::vector<uint32_t> Gear(TESObjectREFR* ref, bool armourOnly);
    std::vector<net::WornItem> WornGear(TESObjectREFR* ref);
    bool Wear(TESObjectREFR* ref, const net::WornItem& item);
    bool EquipPipBoyItemNow(TESObjectREFR* ref, TESForm* item, bool noUnequip);
    bool IsPastIntro();
    bool IsQuestStageDone(uint32_t id, uint8_t stage);
    bool InDocMitchellsHouse();
    std::vector<std::string> LoadOrder();
    std::vector<std::string> LoadedMods();

    TESObjectREFR* SpawnStandIn(const char* name, const net::PlayerLooks* looks = nullptr);

    void BringToPlayer(TESObjectREFR* ref);
    void MoveOnto(TESObjectREFR* ref, TESObjectREFR* to);
    std::vector<uint32_t> Followers();
    bool IsTeammate(TESObjectREFR* ref);
    std::vector<uint32_t> Teammates();
    bool IsWaiting(TESObjectREFR* ref);
    void SetWaiting(TESObjectREFR* ref, bool waiting);
    TESForm* FollowPackage(TESObjectREFR* target);
    void GivePackage(TESObjectREFR* ref, TESForm* package);
    void DropPackage(TESObjectREFR* ref);
    uint32_t CurrentPackage(TESObjectREFR* ref);
    bool InCombat(TESObjectREFR* ref);
    bool CompanionWheelOpen();

    bool WatchPlayerCommands();
    bool WatchObjectCommands();
    void WatchObjects(bool on);
    struct ObjectChange
    {
        uint32_t ref;
        bool played;
        uint16_t group;
        bool init;
        bool destroyed;
    };
    std::vector<ObjectChange> TakeObjectChanges();
    bool IsDestroyed(const TESObjectREFR* ref);
    void SetDestroyedFlag(TESObjectREFR* ref, bool destroyed);
    bool PlayObjectGroup(TESObjectREFR* ref, uint16_t group, bool init);
    const char* PlayableGroupName(uint16_t group);
    const void* Model(TESObjectREFR* ref);
    void DestructiblesNear(std::vector<TESObjectREFR*>& out, float range);
    float ObjectFullHealth(const TESObjectREFR* ref);
    float ObjectHealth(const TESObjectREFR* ref);
    void DamageObjectBy(TESObjectREFR* ref, float damage);
    float ObjectSelfDamage(const TESObjectREFR* ref);
    void HoldRewardsFrom(const TESObjectREFR* ref, uint32_t ms);
    bool WatchActivations();
    void KeepActivations(bool on);
    std::vector<uint32_t> TakeActivations();
    bool UsedLikeActivator(const TESObjectREFR* ref);
    net::HeadingTo TakeDoorTrip();
    // the boat to the Fort: where a player is, and which player a companion follows (0: the host)
    void BoatNeeds(std::function<bool(uint8_t, coop::Pose&)> poseOf, std::function<uint8_t(uint32_t)> leaderOf);
    uintptr_t CommandCode(const char* name);
    void SendQuestCommandsOf(std::function<bool(uint32_t)> hostRuns);
    std::vector<net::QuestCommand> TakeQuestCommands();
    // again: a stage already done runs once more, if the quest lets it
    bool RunQuestCommand(const net::QuestCommand& command, const char** skipped, bool again = false);
    void FinishFriendsSurgery(const net::QuestCommand& command);   // before the command itself is run
    void HoldPlayerEffects(bool on);
    bool PlayerEffectsHeld();
    void PutGateDoorsBack(uint32_t now);
    void LabEmptyMoveGuard(bool on);   // tests
    // While an object's script runs in a place our game only runs because a friend is there: what it does to "the
    // player" (moves them, takes their controls, asks them something, saves) is that friend's, not our player's
    class FriendsPlaceRun
    {
    public:
        explicit FriendsPlaceRun(const TESObjectREFR* object);
        ~FriendsPlaceRun();
        FriendsPlaceRun(const FriendsPlaceRun&) = delete;
        FriendsPlaceRun& operator=(const FriendsPlaceRun&) = delete;

    private:
        bool m_before;
    };
    void UpdateOwnUseLock(uint32_t now, bool inConversation);
    bool OwnUseHoldsControls();
    bool SentByOwnUse(const TESObjectREFR* actor, bool take);
    // the NPC our own use has talk to us, and the topic it starts with (0: its greeting)
    TESObjectREFR* TakeOwnUseTalk(uint32_t& topic);
    bool TakeSceneTalk();   // the conversation that opens now is with us: a scene that holds our player started it
    // the host: someone's script starts a talk with "the player" where only a friend is; that friend's to have
    struct FriendsTalk { uint32_t npc = 0, topic = 0; uint8_t patient = 0xFF; };
    std::vector<FriendsTalk> TakeFriendsTalks();
    bool OpenConversation(TESObjectREFR* npc, uint32_t topic = 0);
    // what our own line has us use or go to, done once no menu is open
    void DoLineUses(uint32_t now);
    void GiveBackOwnUseControls(const char* why);
    void ActivateAsPlayer(TESObjectREFR* ref);
    bool LabActivate(TESObjectREFR* ref);
    void MirrorPlayerCommands(bool on);
    void ScreenFromHost(bool on);
    // friends: whether the host's game runs this NPC (scripts here don't kill those)
    void HostRunsNpc(bool (*runs)(const TESObjectREFR* npc));
    // friends: NPCs the host runs are hurt and killed by its game only, and their death reaches their scripts here
    // when it is a death there too. Each frame: our refs of them, and whether they are dead there
    bool InstallHostNpcGuards();
    // each frame: xNVSE writes its own jump over ours when something first listens for another kind of event
    void KeepHostNpcGuards();
    // Someone who fights a friend's character: their group turns on the players, also where the game let the moment pass.
    void TurnGroupOn(TESObjectREFR* actor, TESObjectREFR* standIn, uint32_t now);
    void ForgetTurnedGroups();
    bool IsSharedCopy(TESObjectREFR* actor);   // made here for an NPC the host shares now
    void SetHostNpcs(bool friendGame, const std::vector<std::pair<uint32_t, bool>>& npcs);
    bool HostRunsActor(TESObjectREFR* actor);
    // while one lives, health and deaths the mod sets go through
    struct ModsOwnHurt
    {
        ModsOwnHurt();
        ~ModsOwnHurt();
        ModsOwnHurt(const ModsOwnHurt&) = delete;
        ModsOwnHurt& operator=(const ModsOwnHurt&) = delete;
    };
    // tests: a console kill, the player as killer, done here alone even on an NPC the host runs
    bool LabKillHere(TESObjectREFR* npc);
    void SkipIntroPopups(bool on, const std::vector<std::string>& loadOrder);
    bool TakeScriptKill();
    void DialogueLineRunning(bool running);
    std::vector<net::PlayerCommand> TakePlayerCommands();
    bool ApplyPlayerCommand(const net::PlayerCommand& c);
    int GiveBackAfterReplay();
    void Move(TESObjectREFR* ref, const coop::Pose& pose);
    bool TravelTo(const coop::Pose& pose);
    bool MoveIntoPlace(TESObjectREFR* ref, const coop::Pose& pose);
    void Turn(TESObjectREFR* ref, float heading);
    void SetPitch(TESObjectREFR* ref, float pitch);
    void LogAimSlots(TESObjectREFR* ref);
    void SetWeaponOut(TESObjectREFR* ref, bool out);
    void SetDragging(bool on);
    bool* PlayerAlwaysRun();
    void SetAlert(TESObjectREFR* ref, bool alert);
    void SetRestrained(TESObjectREFR* ref, bool on);
    void SetCombatOff(TESObjectREFR* ref, bool off);
    void EvaluatePackage(TESObjectREFR* ref);
    bool Jump(TESObjectREFR* ref);
    uint16_t MovementFlags(TESObjectREFR* ref);
    void SetMovementFlags(TESObjectREFR* ref, uint16_t flags);
    void SetUpGearLockers(const std::vector<std::string>& loadOrder);
    bool IsGearLocker(uint32_t ref);
    void UpdateRewardBoxes(bool host);
    void UpdateRoomLocker();
    void ReplayingOthersLine(bool on, uint8_t player = 0xFF);
    std::vector<net::PlayerCommand> GearForJoiner(uint8_t joiner);

    // Places where a guard takes weapons (coop/searches.h). <used>: the door, or the guard spoken to.
    struct PlayerCommandFor { uint8_t player; net::PlayerCommand command; };
    void SearchTurn(const TESObjectREFR* used, uint8_t player);
    // the player a guard is to search now, or <otherwise>
    uint8_t SearchGreets(const TESObjectREFR* guard, uint8_t otherwise);
    void OwnSearchUse(const TESObjectREFR* used);                      // our player's
    void OthersSearchUse(const TESObjectREFR* used, uint8_t player);   // another player's, about to run here
    void OwnSearchTold(uint32_t form, uint32_t var, uint64_t bits);    // the host's game set this variable here
    void ReplayFor(uint8_t player);   // whose use or line runs here until the next call
    void SearchJoined(uint8_t player);
    void SearchVarsAsked(uint8_t player);
    std::vector<net::PlayerCommand> SearchGearBack();   // everything a player's own search lockers still hold
    void SearchesLoaded();
    std::vector<coop::Searches::Saved> SearchesToSave();
    bool RestoreSearch(const coop::Searches::Saved& s);
    void UpdateSearches(uint32_t now, const std::vector<uint8_t>& friends, std::vector<PlayerCommandFor>& commands,
        std::vector<std::pair<uint8_t, net::ScriptVar>>& vars);
    // the host's game runs a friend's dialogue line: "player" in it is that friend's stand-in, and what it does to
    // the player (items, perks, notes, factions) goes to the friend's game instead (dialogue.cpp)
    void LineSpeakerStandIn(TESObjectREFR* standIn);
    // the host's game: who said a line to this NPC (coop::DoctorPatients::kHost: we did). A doctor's cure and its
    // screen effects go to that player's game
    void SpokeWith(const TESObjectREFR* npc, uint8_t player);
    void ForgetPatients();
    struct PatientCommand { uint8_t player; net::PlayerCommand command; };
    std::vector<PatientCommand> TakePatientCommands();
    std::vector<net::PlayerCommand> TakeLineCommands();
    void LookAtQuestsNow();   // the host's game: send quest changes at the next frame, not within a second
    void RemoveAllItems(TESObjectREFR* ref);
    bool AddAndEquip(TESObjectREFR* ref, uint32_t formId, coop::GivenRounds* given = nullptr);
#ifdef NVCOOP_LAB
    bool LabTake(uint32_t formId);   // our player gets one and uses it, a drug too
#endif
    void RemoveItem(TESObjectREFR* ref, uint32_t formId);
    void EquipOwn(TESObjectREFR* ref, uint32_t formId);   // an item it carries, or nothing happens
    struct MyAttack
    {
        uint8_t shots = 0;
        bool release = false;
        bool reload = false;
    };
    MyAttack TakeMyAttacks();
    void PlayAttack(TESObjectREFR* ref, const std::vector<uint32_t>& worn, uint8_t shots);
    void ReleaseThrow(TESObjectREFR* ref, const std::vector<uint32_t>& worn);
    void Remove(TESObjectREFR* ref);
    void Park(TESObjectREFR* ref, uint32_t key);
    // A parked actor moved to the player but still switched off: put it in place, then SetEnabled. Switching it on
    // first and moving it in the same frame once left the game's model loader with a freed task for it
    // (FalloutNV.exe+4DD9D).
    TESObjectREFR* TakeParked(uint32_t key);
    std::vector<uint32_t> ParkedRefIds();
    void ForgetParked();
    std::tuple<size_t, uint64_t, uint64_t> ParkedCounts();
    void Notify(const char* text);
    bool AskYesNo(const std::string& text, int id);
    void ShowMessage(const std::string& text);
    void RetryMessageBoxes();
    bool AddCoopToMainMenu(void (*onHost)(), void (*onJoin)());
    enum class EntryState { None, Typing, Done, Cancelled };
    bool StartTextEntry();
    void StopTextEntry();
    EntryState TextEntryState();
    size_t TextEntryLength();
    std::string TakeTextEntry();
    void TypeIntoEntry(const std::string& text);
    bool MainMenuMade();
    bool InstallLoadCheck(bool (*mayLoad)(const std::string& save));
    int TakeAnswer(int id);
    constexpr int kNeverShown = -2;
    bool AskChoice(const std::string& text, const std::vector<std::string>& buttons, int id);
    int TakeChoice(int id);
    void DropQuestion(int id);
    bool QuestionOpen();
    bool MessageShows(const std::string& text);
    std::string MessageText();
    bool SetMessageText(const std::string& text);
    bool SetMessageButton(int index, const std::string& label);
#ifdef NVCOOP_LAB
    bool LabPressMessage(int index);   // the open message box's button, from 0, as if clicked
    bool LabMessageOpen();
#endif
    void OpenLoadMenu();
    void QuitGame();
    bool RunInBackground(bool on);
    void Notify(const char* text, float seconds);

    bool AiStateBits(TESObjectREFR* ref, uint32_t& out);
    int AnimAction(TESObjectREFR* ref);
    void ConsolePrint(const char* text);

    bool IsActor(const TESObjectREFR* ref);
    void NearbyActors(std::vector<TESObjectREFR*>& out);
    std::vector<uint32_t> StopFightsWithNoTarget(int& fighting, int& forced, const std::vector<uint32_t>& noOne);
    const char* Name(const TESObjectREFR* ref);
    struct BaseInfo
    {
        uint32_t base = 0, leveledBase = 0, leveledActor = 0;
        uint8_t baseType = 0, leveledBaseType = 0, leveledActorType = 0;
    };
    BaseInfo DescribeBase(TESObjectREFR* ref);
    TESObjectREFR* PlaceActor(uint32_t baseId);
    bool TakesFromLevelledList(uint32_t baseId);
    uint32_t LevelledBaseFor(uint32_t baseId, uint32_t rolledId);
    bool Is3DLoaded(TESObjectREFR* ref);
    float Health(TESObjectREFR* ref);
    int PlayerLevel();
    float MaxHealth(TESObjectREFR* ref);
    void ChangeHealth(TESObjectREFR* ref, float amount);
    float PlayerMedicine();
    bool CastOnSelf(TESObjectREFR* ref, uint32_t formId);
    void MakeCompanion(TESObjectREFR* ref);
    void StopFighting(TESObjectREFR* ref);
    void SetPlayerEssential(bool on);
    void SetEssential(TESObjectREFR* ref, bool on);
    bool IsEssential(TESObjectREFR* ref);   // its base's flag (not SetActorRefEssential)
    void KillPlayer();
    void Kill(TESObjectREFR* ref, uint16_t limbs = 0);
    void Unprotect(TESObjectREFR* ref);
    void KillPlain(TESObjectREFR* ref);
    // killed by our player: the game pays its XP and karma, counts it and sees it as our crime
    // as our player's kill; one a friend made says so with the friend's character, whom the witnesses are asked about
    void KillByPlayer(TESObjectREFR* ref, TESObjectREFR* friendsCharacter = nullptr);
    bool AiThreadsRunning();
    uint16_t LimbsGone(TESObjectREFR* ref);
    uint16_t GoneLimbsMask(TESObjectREFR* ref);
    const char* LimbNode(TESObjectREFR* actor, int limb);
    void SetMaxHealth(TESObjectREFR* ref, float health);
    std::vector<TESObjectREFR*> MapMarkers();
    bool CanTravelTo(const TESObjectREFR* marker);
    std::string MarkerName(const TESObjectREFR* marker);
    void UnlockTravel(TESObjectREFR* marker);
    TESForm* TeleporterItem();
    int ItemCount(TESObjectREFR* ref, TESForm* item);
    void SetRefMapMarker(TESObjectREFR* ref, bool on);
    void SetOnCompass(TESObjectREFR* actor, bool on);
    std::string FurnitureAnim(TESObjectREFR* actor);
    void PlayAnimFile(TESObjectREFR* actor, const std::string& path);
    void StopAnimFile(TESObjectREFR* actor, const std::string& path);
    bool IsPlayingAnimFile(TESObjectREFR* actor, const std::string& path, bool loop = true);
    void SetCollision(TESObjectREFR* actor, bool on);
    void SetActorAlpha(TESObjectREFR* actor, float alpha);
    uint8_t PlayerDisabledControls();
    TESObjectREFR* SitInNearestChair(TESObjectREFR* actor);
    uint32_t PlayedIdle(TESObjectREFR* ref);
    bool PlayIdle(TESObjectREFR* ref, uint32_t idleId);
    void PlayNpcAttack(TESObjectREFR* ref, uint8_t shots);
    void ReleaseNpcThrow(TESObjectREFR* ref);
    uint32_t HeldWeaponId(TESObjectREFR* ref);
    bool HoldsHarmless(TESObjectREFR* ref);
    struct GunState { uint32_t weapon = 0; int rounds = -1; };
    int CountShots(TESObjectREFR* ref, GunState& state);
    void StopIdle(TESObjectREFR* ref);
    void Resurrect(TESObjectREFR* ref);
    void NoteMadeCharacters(const std::vector<uint32_t>& refIds);
    bool RunConsoleLine(const char* line, TESObjectREFR* on = nullptr);
    // the actor's fight picks this target whatever the game would pick, until told nullptr
    void KeepTarget(uint32_t actor, TESObjectREFR* target);
    void KeepNoTargets();
    bool InstallKeptTargets();
    int Senses(TESObjectREFR* actor, TESObjectREFR* who);   // 1: it has them in sight, 2: it has noticed them
    std::string Evaluate(const char* expression, TESObjectREFR* on = nullptr);
#ifdef NVCOOP_LAB
    void LabRunScripts(int ms);   // a tiny script through the game's script runner, over and over
#endif
    std::vector<uint32_t> SavedMadeCharacters();
    void NoteLostCopies(const std::vector<std::pair<uint32_t, uint32_t>>& refsAndBases);
    std::vector<std::pair<uint32_t, uint32_t>> SavedLostCopies();
    // " FF0013A2 (flags 0004050A, cell 000DEA7D, base FF0013A1 type 2A)" for each, or " FF0013A2 (gone)": for the log around a load
    std::string DescribeRefs(const std::vector<uint32_t>& ids);
    void ResetAnimation(TESObjectREFR* ref, int how);
    bool InScriptAnimation(TESObjectREFR* ref);
    bool Reload(TESObjectREFR* ref, int animType);
    uintptr_t ReloadFunction(TESObjectREFR* ref);
    bool IsAttackAction(int action);
    bool IsReloadAction(int action);
    bool IsThrowRelease(int action);

    struct SeenExplosion
    {
        uint32_t form = 0;
        uint32_t space = 0;
        float x = 0, y = 0, z = 0;
        bool ours = false;
        bool objectsOwn = false;
    };
    bool WatchExplosions();
    std::vector<SeenExplosion> TakeExplosions();
    bool ShowExplosion(uint32_t form, uint32_t space, float x, float y, float z);
    bool IsAttackPhase(int action);
    void SetGhost(TESObjectREFR* ref, bool on);
    bool IsGhost(TESObjectREFR* ref);
    void SetUnconscious(TESObjectREFR* ref, bool out);
    void WakeUp(TESObjectREFR* ref);
    void SetPlayerControls(bool on);
    bool IsControlPressed(int control);
    int LifeState(const TESObjectREFR* ref);
    bool IsKnockedOut(const TESObjectREFR* ref);
    bool IsDead(const TESObjectREFR* ref);
    int PlayerPerkRank(uint32_t perk);
    TESObjectREFR* KillerOf(TESObjectREFR* actor);
    bool IsCreatureType(TESObjectREFR* ref, int type);
    bool GlobalNumber(uint32_t global, float& value);
    bool SetGlobalNumber(uint32_t global, float value);
    void LevelUpNote(int action);
    bool InMenu();
    bool MenuOpen(uint32_t menu);   // is this menu id in the menu stack
    // the factions an actor is in and its rank in each (below 0: taken out of it): its base's (or its template's, when
    // the base takes factions from it) with the reference's own changes on top
    std::map<uint32_t, int> Factions(TESObjectREFR* ref);
#ifdef NVCOOP_LAB
    bool OnlyPauseMenuUp();         // tests: the pause menu is the only menu up
    // tests: the factions an actor is in, as "<faction hex>:<rank>" separated by commas, sorted
    std::string LabFactions(TESObjectREFR* ref);
    uint32_t LabTemplate(TESObjectREFR* ref);
    bool LabLook(TESObjectREFR* ref);   // tests: our player looks at it
    bool LabGrab(TESObjectREFR* ref);   // tests: our player carries it, as with the grab key held down
#endif
    bool IsKeyPressed(int key);
    bool OpenChat(const std::string& prompt = "Say: ");
    bool ChatTyping();
    void CancelChat();
    bool KeyDown(int key);
    bool ApplyBalance(const coop::Balance* balance);
    bool BalanceOn();
    std::string LabStock(uint32_t base);
    bool IsShopChest(const TESObjectREFR* box);   // only known once co-op balanced has been on
    void ShopChances(bool on);   // the lists shops sell from give as often as in the plain game, or as balanced
    int QuestStage(uint32_t quest);
    bool LeaveTutorial();
    void RemoveTutorialFades();
    void HoldTutorial(bool hold);
    bool ActivateByPlayer(uint32_t ref, bool moveHereFirst);
    bool GiveStarterGear();
    bool SetMouth(TESObjectREFR* actor, float opening);
    void ShowTalking(bool talking);
    void TypeChat(unsigned char c);
    std::vector<std::string> UpdateChat();
    void ShowChatAbove(int slot, const TESObjectREFR* who, const std::string& text);
    void UpdateChatAbove();
    struct FriendMark
    {
        TESObjectREFR* who = nullptr;
        std::string text;
        bool downed = false;
        coop::HealthBar health;
    };
    void ShowFriendMarkers(const std::vector<FriendMark>& friends);
    void ShowReviveBar(const std::string& text);
    void ShowRecordingSign(bool on);
    void HideTalkPromptOnFriends();
    bool IsStandIn(const TESObjectREFR* ref);
    bool InstallAllyDetectionSkip();
    bool InstallDetectionNearFriends();
    void SetDetectionAnchors(const std::vector<uint32_t>& refs);
    std::string DetectionStats();
    std::string SightTest(uint32_t watcherId, uint32_t targetId);
    struct TalkLogLook
    {
        float scale = 1;
        float gap = 6;
        int place = 0;
        float xPercent = 2, yPercent = 25;
        float width = 600;
        bool alignRight = false;
        bool dividers = true, hudColor = true;
        int style = 1;
        uint8_t red = 255, green = 255, blue = 255;
    };
    void ShowTalkLog(const std::vector<coop::TalkLog::Shown>& lines, const TalkLogLook& look);
    struct ChatPanelLook
    {
        int xPercent = 98, yPercent = 45;
        float width = 500, scale = 0.65f, gap = 6;
        bool alignRight = true, dividers = true;
        int style = 1;
    };
    void ShowChatPanel(const std::vector<coop::ChatPanelRow>& rows, const ChatPanelLook& look);
    int TakeChatScroll();
    void SetSpeedMult(TESObjectREFR* actor, int mult);
    float CachedRunSpeed(TESObjectREFR* actor);
    std::vector<std::string> ModAnimFiles(TESObjectREFR* actor);
#ifdef NVCOOP_LAB
    float LabHeadHeight(TESObjectREFR* actor);   // its head bone above its feet: about 110 standing, under 40 lying
    std::string LabPlaying(TESObjectREFR* actor);   // the animation files it plays, with their states
#endif
    void SetAnimOverride(TESObjectREFR* actor, const std::string& path, bool on);
    float DistanceToPlayer(const TESObjectREFR* ref);
    bool InLoadingScreen();

    float LoadedReach();
    int LoadedGrid();
    int ExteriorCellBuffer();
    bool InMenuMode();
    void OpenMenus(char* out, size_t size);
    bool QuantityPromptOpen();
    bool SetFieldOfView(int degrees);
    bool ReadMyLooks(net::PlayerLooks& out);
    bool ApplyLooks(TESObjectREFR* standIn, const net::PlayerLooks& looks, bool* headRemade = nullptr);
    bool RemakeFace(TESObjectREFR* standIn);
    const void* FaceNode(TESObjectREFR* standIn);
    void FaceToneFrame();

    void DoorsNear(std::vector<TESObjectREFR*>& out, float range, bool alsoFarInteriors = false);
    struct DoorInfo
    {
        int open = 0;
        bool locked = false;
        int lockLevel = 0;
        bool leadsAway = false;
    };
    DoorInfo ReadDoor(TESObjectREFR* ref);
    int GameSaysLocked(TESObjectREFR* ref);
    uint8_t PileKind(TESObjectREFR* actor);
    void MakePile(TESObjectREFR* actor, uint8_t kind);
    void SetDoorOpen(TESObjectREFR* ref, bool open);
    void SetDoorLocked(TESObjectREFR* ref, bool locked, int level);

    void TerminalsNear(std::vector<TESObjectREFR*>& out, float range, bool alsoFarInteriors = false);
    void ContainersNear(std::vector<TESObjectREFR*>& out, float range, bool alsoFarInteriors = false);
    void MinesNear(std::vector<TESObjectREFR*>& out, float range);
    int MineState(const TESObjectREFR* ref);
    bool TurnOffMine(TESObjectREFR* mine);
    bool MineExplosion(TESObjectREFR* mine);
    bool SetMineRules(TESObjectREFR* const* puppets, size_t count, bool friendGame);
    bool HoldLevelUp(bool fighting);
    // for the quests that run for each player: whether the host says enemies go for us, and whether we are down
    void TellOwnQuests(bool enemies, bool down);
    TESObjectREFR* OpenContainer();
    TESObjectREFR* MerchantContainerOf(TESObjectREFR* merchant);
    TESObjectREFR* CrosshairRef();
    struct CrosshairPick
    {
        bool hit = false;
        float at[3] = {};
        float distance = 0;
        char what[64] = {};
        coop::PingThing thing = coop::PingThing::Nothing;
        uint32_t ref = 0;
        std::string name;
    };
    bool CrosshairPoint(CrosshairPick& out);
    bool SpotOnScreen(const float (&at)[3], float& x, float& y, bool& inView);
    bool OverHead(TESObjectREFR* ref, float (&at)[3], float fallbackHeight = 130.0f);
    bool WouldAttackPlayer(TESObjectREFR* actor);
    struct PingMark
    {
        bool active = false;
        std::string text;
        float at[3] = {};
        uint8_t kind = 0;
    };
    void ShowPings(const std::array<PingMark, coop::kPingSlots>& marks, coop::PingIcons icons);
    void PlayPingSound(int choice);
    struct Item { uint32_t id; int32_t count; uint8_t health = net::kNoCondition; uint8_t mods = 0; };
    constexpr size_t kMaxItemKinds = 500;
    bool Contents(TESObjectREFR* ref, std::vector<Item>& out);
    void ChangeItem(TESObjectREFR* ref, uint32_t itemId, int32_t delta);
    void ChangeItem(TESObjectREFR* ref, const net::ItemCount& kind);
    void Activate(TESObjectREFR* ref);
    void RefreshItemList();
    void UpdateInventoryGate(uint32_t now);
    bool InventoryBusy(TESObjectREFR* ref);
    void WhenInventoryFree(TESObjectREFR* ref, std::function<void(TESObjectREFR*)> change);
    void CloseScreenForChange(const char* note);
    void ForgetInventoryGate();
    void ChangeItemNow(TESObjectREFR* ref, const net::ItemCount& kind);
    bool IsItem(uint32_t formId);
    bool IsLootable(TESObjectREFR* ref);
    // the container screen's modes: a box or body, stealing or pickpocketing, a companion's items
    constexpr int kScreenLoot = 1, kScreenSteal = 2, kScreenCompanion = 3;
    // asks the game to open the container screen on ref, as its own uses do
    void OpenContainerScreen(TESObjectREFR* ref, int mode);

    struct QuestInfo
    {
        uint32_t id = 0;
        std::string name;
        uint8_t flags = 0;
        uint8_t stage = 0;
        float delay = 0;
        std::vector<uint8_t> done;
        std::vector<std::pair<uint32_t, uint32_t>> objectives;
    };
    void ReadQuests(std::vector<QuestInfo>& out, bool all);
    bool ReadQuest(uint32_t id, QuestInfo& out);
    void SetQuestFlags(uint32_t id, uint8_t flags);
    void SetQuestStageDone(uint32_t id, uint8_t stage, bool done);
    bool QuestHasStage(uint32_t id, uint8_t stage);
    bool ScriptNamesForm(uint32_t script, uint32_t form);   // the compiled script names this form
    uint32_t ScriptOfRef(const TESObjectREFR* ref);   // the script a reference runs, 0 for none
#ifdef NVCOOP_LAB
    // tests: references near our player whose scripts name a quest, with a stage of it not yet done
    struct LabQuestScript { uint32_t source, script, quest; int stage, next; };
    std::vector<LabQuestScript> LabQuestScripts(const std::function<bool(uint32_t)>& wanted);
#endif
    void SetQuestObjective(uint32_t id, uint32_t objective, uint32_t status);
    uint32_t TrackedQuest();
    bool ShowObjective(uint32_t quest, uint32_t objective, bool on);
    bool CompleteObjective(uint32_t quest, uint32_t objective, bool on);
    bool CompleteQuest(uint32_t quest);
    struct EnableChange { uint32_t ref; bool enabled; };
    std::vector<EnableChange> TakeEnables();
    void SetEnabled(TESObjectREFR* ref, bool enabled);
#ifdef NVCOOP_LAB
    void LabFollowerGuard(bool on);
    // tests: leader leads an NPC that is gone. Then "off": both are switched off, leader first; "on": only next is; "ai":
    // neither, the game's AI comes upon it
    std::string LabLostFollower(TESObjectREFR* leader, TESObjectREFR* next, const std::string& how);
#endif
    // Like SetEnabled, but also for a reference with an enable parent, which the Disable and Enable commands refuse.
    void ForceEnabled(TESObjectREFR* ref, bool enabled);
    bool InDialogue();
    // Before our player is moved: true once no talk is open, else the talk is closed first. The game doesn't expect its
    // talk screen to be open while the player goes elsewhere, and crashed.
    bool EndTalkToTravel(uint32_t now);
#ifdef NVCOOP_LAB
    void LabTalkTravel(bool on);   // tests: off moves our player out of an open talk, as before
#endif
    int32_t PlayerXp();
    int32_t PlayerKarma();
    void GiveXp(int32_t xp);
    void GiveKarma(int32_t karma);
    // sets the player's XP; a level already reached stays
    void SetXp(int32_t xp);
    // the Pip-Boy's "People Killed" and "Creatures Killed"; -1 if the game can't tell
    enum class KillStat { People = 0, Creatures = 1 };
    int32_t KillCount(KillStat stat);
    void ChangeKillCount(KillStat stat, int32_t by);
    struct ReputationInfo { uint32_t form; std::string name; float fame, infamy; };
    std::vector<ReputationInfo> ReadReputations();
    void WriteReputation(uint32_t form, float fame, float infamy);
    void CloseMenu();
    TESObjectREFR* DialoguePartner();
    struct Spoken
    {
        uintptr_t id = 0;
        const char* text = "";
        uint32_t topic = 0, info = 0;
        int response = 0;
    };
    Spoken SpokenNow();
    uint32_t DialogueTopic();   // the open conversation's topic, also before anything of it is said
    bool IsTalking(const TESObjectREFR* actor);
    bool InstallSayHooks();
    int KeepVatsAtFullSpeed();
    void KeepVatsFeel();
    bool PlayVatsInOwnView();
    void SetKillCamMode(uint32_t mode, bool hold);
    void SetVatsOwnViewPlayback(bool on);
    bool NoDeathPlaybackWhenDowned();
    void SetDownedDeathPlayback(bool on);
    uint32_t VatsMode();
    void SetWorldSpeed(float speed);
    bool WatchSpeedChanges();
    struct Sound { uint32_t id = 0xFFFFFFFF; uint8_t assumeSuccess = 0; uint32_t state = 0; };
    bool SayLine(TESObjectREFR* speaker, uint32_t topic, uint32_t info, int response, Sound& sound);
    void StopSound(Sound& sound);
    bool StopSpeaking(const TESObjectREFR* speaker);
    bool IsPlaying(Sound& sound);
    void EndSubtitle(const std::string& text);
    bool SaidForOthers(const TESObjectREFR* speaker, const void* info);
    std::vector<coop::ReplayedLine> ReplayedLinesToSave();
    void RestoreReplayedLine(const coop::ReplayedLine& line);
    struct RadioLineStart
    {
        uint32_t station = 0, info = 0, part = 0;
        size_t line = 0;
        std::vector<net::RadioPick> run;
        bool fromHost = false;
    };
    std::vector<RadioLineStart> TakeRadioLineStarts();
    bool TunePipboyRadio(TESObjectREFR* station);
    void RadioFromHost(bool on);
    void HostRadioLine(const net::RadioLine& line);
    void UpdateRadios();
    void ShowSubtitle(TESObjectREFR* speaker, const char* text, bool always = false);
    void* TopicInfo(uint32_t id);
    uint32_t TopicInfoId(const void* info);
    std::string TopicInfoPrompt(const void* info);
    std::string PlayerReplyText(uint32_t topic, uint32_t info);
    bool HasResultScript(void* info, bool onEnd);
    uint16_t ScreenCommandIn(void* info, bool onEnd, int* statements = nullptr);
    // a line's result script with "player" made to mean another actor; call again with the two swapped to undo
    int SwapRefsInResultScript(void* info, bool onEnd, TESObjectREFR* from, TESObjectREFR* to);
    // what of a friend's own line its own game runs: only what opens a screen, adds a topic or shows a message,
    // inside the line's ifs; the host's game runs the rest (dialogue.cpp)
    enum class FriendPart { Nothing, Some, Unreadable };
    FriendPart FriendPartOf(void* info, bool onEnd, std::vector<uint8_t>& data, int& kept, int& dropped);
    // the game's own steps for a line said (marked said, so a line said once isn't said again) without its script
    void RunWithoutScript(void* info, bool onEnd, const std::function<void()>& run);
    // a line said to another player: marks it said here too (only a line said once that has a script: a greeting
    // that changes nothing is for each player to hear), and makes known the topics it lists
    void HeardSaid(void* info);
    bool MattersToOthers(void* info);   // HeardSaid does something for it
    bool MoreToSay();   // the conversation screen's line has a response still to come
    bool RunWithScriptData(void* info, bool onEnd, std::vector<uint8_t>& data, const std::function<void()>& run);
    std::string FindLabLine(const char* kind, int skip);
    void Greet(TESObjectREFR* actor);
    bool IsEnabled(const TESObjectREFR* ref);
    std::vector<std::tuple<uint32_t, uint32_t, uint32_t>> PlayerObjectives(size_t& targets);
    void QuestFingerprints(std::vector<std::pair<uint32_t, uint32_t>>& out);
    void WriteQuest(const QuestInfo& q);
    std::string QuestName(uint32_t id);
    size_t DetachQuestScripts(bool (*accept)(uint32_t id, const void* context), const void* context);
    size_t PutBackQuestScripts();
    // The quests that run in each player's own game: the screen effects their scripts start and end are that player's
    void NoteOwnQuests(bool (*isOwn)(uint32_t id, const void* context), const void* context);
    std::vector<std::pair<uint32_t, double>> QuestVariables(uint32_t id);
    void* SwapQuestScript(uint32_t id, void* script);
    void* QuestScript(uint32_t id);

    void ItemsNear(std::vector<TESObjectREFR*>& out, float range, bool alsoFarInteriors = false);
    void MovablesNear(std::vector<TESObjectREFR*>& out, float range, bool alsoFarInteriors = false);
    bool Get3DPosition(TESObjectREFR* ref, float& x, float& y, float& z);
    struct WorldItem
    {
        uint32_t base = 0;
        int count = 1;
        uint32_t flags = 0;
        bool inCell = false;
        float x = 0, y = 0, z = 0;
        float rx = 0, ry = 0, rz = 0;
    };
    WorldItem ReadWorldItem(TESObjectREFR* ref);
    bool IsThere(const WorldItem& item);
    TESObjectREFR* TopEnableParent(TESObjectREFR* ref);
    // on is what its enable parent asks for now (true when it has none)
    bool EnableParentWantsOn(TESObjectREFR* ref);
    struct Condition { uint8_t health = net::kNoCondition; uint8_t mods = 0; };
    Condition ItemCondition(TESObjectREFR* ref);
#ifdef NVCOOP_LAB
    void LabListGuard(bool on);     // off: a freed object that a cell still lists is used like any other
    std::string LabListed();
    std::string LabCellLists();     // objects the cells here still list though the game has freed them
    std::string LabFreedUser(const std::string& what);   // tests: "on", "off", or ask an object here for its freed user
    std::string LabFreedItem();     // tests: the look at the items here, with a freed weapon in the cell's list
#endif
    TESObjectREFR* PlaceItem(uint32_t base, int count, float x, float y, float z, uint8_t health = net::kNoCondition,
        uint8_t mods = 0);
    void MoveItem(TESObjectREFR* ref, float x, float y, float z, float rx, float ry, float rz);
    uint32_t GrabbedItem();
    void LetGoOfGrab();   // our player drops what it carries
    void RemoveWorldItem(TESObjectREFR* ref);
    struct Hit { uint32_t targetRef; uint32_t attackerRef; float damage; bool killed; };
    std::vector<Hit> TakeHits();
    std::vector<Hit> TakeSeenHits();   // every hit since the last call, whoever made it
    void ApplyHit(TESObjectREFR* target, TESObjectREFR* by, float damage);
    uint32_t CombatTarget(TESObjectREFR* actor);
    int WouldAttack(TESObjectREFR* npc, TESObjectREFR* target);   // the game's own GetShouldAttack; -1: can't be asked
    void ForceTarget(TESObjectREFR* actor, TESObjectREFR* target);
    bool IsGeneric(TESObjectREFR* actor);
    TESObjectREFR* PlaceExtraEnemy(TESObjectREFR* like, TESObjectREFR* target);
    int ThinAmmo(TESObjectREFR* body, int keptPercent);
}
