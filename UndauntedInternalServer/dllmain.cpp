#include "CityIdlePolicy.h"
#include "ServerRpcGuard.h"
#include <filesystem>
#include <fstream>
#include "HuntIdlePolicy.h"
#include "NativeDiagnostics.h"
#include "ConsoleVisibility.h"
#include "ConnectedPlayerSnapshot.h"


#include "ServerFrameLimit.h"
#include <chrono>
#include <thread>


#include <windows.h>
#include <shellapi.h>
#include <string>
#include <vector>
#include <thread>
#include <iostream>
#include <ranges>
#include <cwchar>
#include <map>
#include <array>

#include "framework.h"
#include "SDK.hpp"
#include "ServerLocale.h"
#include "MinHook/MinHook.h"
#include "constants.h"
#include "Networking.h"
#include "FallRecovery.h"
#include "TrialsSchedule.h"
#include "AutoPressStart.h"
#include "CellFusionTime.h"
// #include "NoPlatinumPrice.h"  // 1.4.3 QoL stub
#include "RamsStorePilot.h"
#include "DeveloperStyle.h"
#include "DualSense.h"
#include "DualSenseIcons.h"

#include "SDK/GameplayAbilities_parameters.hpp"
#include "SDK/Archon_parameters.hpp"
#include "SDK/lantern_equipped_ab_parameters.hpp"

using namespace SDK;

static bool IsRunningUnderWine() {
    HMODULE Ntdll = GetModuleHandleW(L"ntdll.dll");
    return Ntdll != nullptr && GetProcAddress(Ntdll, "wine_get_version") != nullptr;
}

#include <cstdio>

static void BootLog(const char* Msg) {
    FILE* F = nullptr;
    if (fopen_s(&F, "D:/Dauntless_1.4.3/undaunted_boot.log", "a") == 0 && F) {
        fprintf(F, "%s\n", Msg);
        fclose(F);
    }
}

// 1.4.3 runtime vtable probe: logs the image-base-relative RVAs of live UE4
// object vtables, bypassing the missing RTTI in the static binary.
static void LogObjectVTable(const char* Name, UObject* Object, uintptr_t ImageBase) {
    if (!Object) { char Line[128]; snprintf(Line,sizeof(Line),"%s: null",Name); BootLog(Line); return; }
    uintptr_t V = *reinterpret_cast<uintptr_t*>(Object);
    char Line[160];
    snprintf(Line,sizeof(Line),"%s vtable RVA=0x%llX",Name,(unsigned long long)(V>=ImageBase?V-ImageBase:0));
    BootLog(Line);
}

static void VtableProbeThread() {
    uintptr_t ImageBase = InSDKUtils::GetImageBase();
    BootLog("VtableProbe start");
    char Line[256];

    // Wait for GWorld to become non-null.
    UWorld* World = nullptr;
    for (int Attempt = 0; Attempt < 120; ++Attempt) {
        World = *reinterpret_cast<UWorld**>(ImageBase + Offsets::GWorld);
        if (World) break;
        Sleep(1000);
    }
    if (!World) { BootLog("VtableProbe: no GWorld"); return; }

    snprintf(Line, sizeof(Line), "ImageBase=0x%llX", (unsigned long long)ImageBase); BootLog(Line);
    LogObjectVTable("GWorld live", World, ImageBase);

    // DAT_1454D94E0: the GEngine candidate that calls virtual slot 0x288 with XMM1 float.
    void* P1 = *reinterpret_cast<void**>(ImageBase + 0x54D94E0);
    snprintf(Line, sizeof(Line), "DAT_1454D94E0=0x%llX", (unsigned long long)P1); BootLog(Line);
    if (P1) {
        uintptr_t V = *reinterpret_cast<uintptr_t*>(P1);
        snprintf(Line, sizeof(Line), "DAT_1454D94E0 vtable RVA=0x%llX slot0x288=0x%llX", (unsigned long long)(V - ImageBase), (unsigned long long)(*(uintptr_t*)(V + 0x288) - ImageBase)); BootLog(Line);
    }

    // DAT_145463A78: the GEngine candidate that calls virtual slot 0x3E8 with XMM1 float.
    void* P2 = *reinterpret_cast<void**>(ImageBase + 0x5463A78);
    snprintf(Line, sizeof(Line), "DAT_145463A78=0x%llX", (unsigned long long)P2); BootLog(Line);
    if (P2) {
        uintptr_t V = *reinterpret_cast<uintptr_t*>(P2);
        snprintf(Line, sizeof(Line), "DAT_145463A78 vtable RVA=0x%llX slot0x3E8=0x%llX", (unsigned long long)(V - ImageBase), (unsigned long long)(*(uintptr_t*)(V + 0x3E8) - ImageBase)); BootLog(Line);
    }

    // OwningGameInstance->Outer as a cross-check.
    if (World->OwningGameInstance) {
        void* Engine = World->OwningGameInstance->Outer;
        snprintf(Line, sizeof(Line), "OwningGameInstance->Outer=0x%llX", (unsigned long long)Engine); BootLog(Line);
        if (Engine) LogObjectVTable("UGameEngine via GI", (UObject*)Engine, ImageBase);
    }

    if (World->NetDriver) {
        LogObjectVTable("GWorld.NetDriver", World->NetDriver, ImageBase);
    }

    BootLog("VtableProbe: done");
}
namespace Globals {
    static bool AmServer = false;
    static uintptr_t BaseAddress = 0x0;
    bool Listening = false;
    bool DoListen = false;
    const wchar_t* ServerAPIKey = nullptr;
    const wchar_t* MapPath = nullptr;
    const wchar_t* BehemothPath = nullptr;
    const wchar_t* MatchmakerHuntId = nullptr;
    const wchar_t* ExpectedPlayerString = nullptr;
    int Port = 0;
    const wchar_t* MyIpAndPort = nullptr;
    std::wstring MetagameAddress;

    bool EnableLogging = true;
}

static ConnectedPlayerSnapshot::Cache ConnectedPlayers;

static const std::wstring& WorkerGameSessionId() {
    static const std::wstring Id = [] {
        wchar_t ReadyFile[32768] = {};
        const auto Length = GetEnvironmentVariableW(L"DR_SERVER_READY_FILE", ReadyFile, 32768);
        return Length > 0 && Length < 32768
            ? ConnectedPlayerSnapshot::SessionIdFromReadyFile(std::wstring_view(ReadyFile, Length)) : std::wstring{};
    }();
    return Id;
}

// Called only from GameEngineTickHook. HTTP workers see copied strings under a
// mutex, never engine objects or the connection array. Pointer values in Shape
// are compared only, so a new connection/controller forces an immediate sample.
static void UpdateConnectedPlayerSnapshot() {
    if (WorkerGameSessionId().empty()) return;
    const auto Now = GetTickCount64();
    static ULONGLONG NextCapture = 0;
    static std::vector<std::array<std::uintptr_t, 4>> PreviousShape;
    auto* World = UWorld::GetWorld();
    auto* Driver = Globals::Listening ? Networking::NetDriver : nullptr;
    if (!Driver || !World || Driver->World != World || World->NetDriver != Driver || Driver->ServerConnection) {
        ConnectedPlayers.Publish({}, Now);
        NextCapture = 0;
        return;
    }

    std::vector<std::array<std::uintptr_t, 4>> Shape;
    std::vector<UNetConnection*> Active;
    bool Complete = true;
    int ConnectionCount = 0;
    const auto Inspect = [&](UNetConnection* Connection) {
        if (!Connection || ++ConnectionCount > ConnectedPlayerSnapshot::MaxConnections) {
            Complete = false;
            return;
        }
        const auto State = *reinterpret_cast<const uint32_t*>(reinterpret_cast<uintptr_t>(Connection) + 0x134);
        if (State != 2 && State != 3) {
            Shape.push_back({reinterpret_cast<uintptr_t>(Connection), 0, 0, State});
            if (State != 1) Complete = false; // Only USOCK_Closed is known inactive.
            return; // A closed/unknown connection may retain stale controller fields.
        }
        auto* Controller = Connection->PlayerController;
        auto* PlayerState = Controller ? Controller->PlayerState : nullptr;
        Shape.push_back({reinterpret_cast<uintptr_t>(Connection), reinterpret_cast<uintptr_t>(Controller),
            reinterpret_cast<uintptr_t>(PlayerState), State});
        if (!Controller || !PlayerState
            || !Controller->IsA(AArchonPlayerController::StaticClass())
            || !PlayerState->IsA(AArchonPlayerState::StaticClass())) {
            Complete = false;
            return;
        }
        Active.push_back(Connection);
    };
    const auto ValidCount = [](const auto& Connections) {
        const int Count = Connections.Num();
        return Count >= 0 && Count <= ConnectedPlayerSnapshot::MaxConnections
            && (Count == 0 || Connections.IsValid());
    };
    if (!ValidCount(Driver->ClientConnections)) Complete = false;
    else for (auto* Connection : Driver->ClientConnections) {
        Inspect(Connection);
        if (!Connection) continue;
        if (!ValidCount(Connection->Children)) { Complete = false; continue; }
        for (auto* Child : Connection->Children) {
            Inspect(Child);
            // UE child connections are one level deep. An unexpected structure
            // makes the snapshot incomplete instead of silently losing players.
            if (!Child || Child->Parent != Connection || Child->Children.Num() != 0) Complete = false;
        }
    }
    if (!Complete) {
        ConnectedPlayers.Publish({}, Now);
        NextCapture = 0;
        return;
    }
    if (Now < NextCapture && Shape == PreviousShape) return;

    ConnectedPlayerSnapshot::Builder Snapshot;
    auto* GameplayStatics = Active.empty() ? nullptr : UArchonGameplayStatics::StaticClass();
    if (!Active.empty() && (!GameplayStatics
        || !GameplayStatics->GetFunction("ArchonGameplayStatics", "IsValidNetId")
        || !UArchonGameplayStatics::GetDefaultObj())) {
        ConnectedPlayers.Publish({}, Now);
        PreviousShape = std::move(Shape);
        NextCapture = Now + 1000;
        return;
    }
    for (auto* Connection : Active) {
        auto* PlayerState = static_cast<AArchonPlayerState*>(Connection->PlayerController->PlayerState);
        // The generated wrapper assumes this function exists. Check it first so
        // an incompatible class cannot turn an unknown identity into a crash.
        if (!PlayerState->Class->GetFunction("ArchonPlayerState", "GetUniqueIdAsString")
            || !UArchonGameplayStatics::IsValidNetId(PlayerState->UniqueId)) {
            Snapshot.Invalidate();
            break;
        }
        const auto Id = PlayerState->GetUniqueIdAsString();
        if (!Id.IsValid() || Id.Num() < 2
            || Id.Num() > static_cast<int>(ConnectedPlayerSnapshot::MaxPlayerIdLength + 1)
            || Id.CStr()[Id.Num() - 1] != L'\0') {
            Snapshot.Invalidate();
            break;
        }
        Snapshot.AddConnection(3, std::wstring_view(Id.CStr(), Id.Num() - 1));
    }
    ConnectedPlayers.Publish(Snapshot.Header(), Now);
    PreviousShape = std::move(Shape);
    NextCapture = Now + 1000;
}

std::map<std::wstring, std::wstring> EndpointMap = {};
void EvalEndpointMap() {
    static bool DidEvalEndpointMap = false;

    if (DidEvalEndpointMap || Globals::MetagameAddress.size() == 0)
        return;

    DidEvalEndpointMap = true;

    EndpointMap = {
        {L"AuthEndpoint", L"http://" + Globals::MetagameAddress + L"/game/login"},
        {L"AuthAvailableEndpoint", L"http://" + Globals::MetagameAddress + L"/checkavailable"},
        {L"AuthTagsEndpoint", L"http://" + Globals::MetagameAddress + L"/tags"},
        {L"AccountInfoEndpoint", L"http://" + Globals::MetagameAddress + L"/accountinfo"},
        {L"DauntlessSessionTokenEndpoint", L"http://" + Globals::MetagameAddress + L"/gamesession/{linkedaccountservice}"},
        {L"CreatePhoenixAccountEndpoint", L"http://" + Globals::MetagameAddress + L"/account"},
        {L"LinkAccountEndpoint", L"http://" + Globals::MetagameAddress + L"/account/link"},
        {L"IsAccountLinkedEndpoint", L"http://" + Globals::MetagameAddress + L"/account/link/{service}/{accountid}"},
        {L"LinkPhoenixToServicePinGenerationEndpoint", L"http://" + Globals::MetagameAddress + L"/account/link/pin/{service}/generate"},
        {L"LinkPhoenixToServicePinStatusEndpoint", L"http://" + Globals::MetagameAddress + L"/account/link/pin/{service}/status"},
        {L"QueryLoginQueueEndpoint", L"http://" + Globals::MetagameAddress + L"/login"},
        {L"PublicAccountInfoEndpoint", L"http://" + Globals::MetagameAddress + L"/accountinfo/public"},
        {L"QueryAccountMappingsEndpoint", L"http://" + Globals::MetagameAddress + L"/account/mapping"},
        {L"PlayerDataMigrationEndpoint", L"http://" + Globals::MetagameAddress + L"/account/migrate"},
        {L"PhoenixEventsEndpoint", L"http://" + Globals::MetagameAddress + L"/event?id={environment}"},
        {L"PhoenixEventsMessageEndpoint", L"http://" + Globals::MetagameAddress + L"/services/T02H74TGF/B8GG4RATX/EGSR335K7as3GFBq4dPCm7js"},
        {L"CharacterEndpoint", L"http://" + Globals::MetagameAddress + L"/character"},
        {L"FindCharacterEndpoint", L"http://" + Globals::MetagameAddress + L"/character/{characterid}"},
        {L"CharacterNameEndpoint", L"http://" + Globals::MetagameAddress + L"/character/name"},
        {L"FindCharactersEndpoint", L"http://" + Globals::MetagameAddress + L"/character/batch/account"},
        {L"ResetCharacterEndpoint", L"http://" + Globals::MetagameAddress + L"/character"},
        {L"InventoryEndpoint", L"http://" + Globals::MetagameAddress + L"/inventory"},
        {L"InventoryGetAllEndpoint", L"http://" + Globals::MetagameAddress + L"/inventory/{accountid}/{characterid}"},
        {L"InventoryGetInstanceItemsEndpoint", L"http://" + Globals::MetagameAddress + L"/inventory/instanceditemsbyaccount"},
        {L"InventoryUpdateInstanceEndpoint", L"http://" + Globals::MetagameAddress + L"/inventory/instanceditem"},
        {L"InventoryMigrateEndpoint", L"http://" + Globals::MetagameAddress + L"/inventory/{characterid}/{gameversion}"},
        {L"DeleteProgressionEndpoint", L"http://" + Globals::MetagameAddress + L"/progression/{accountid}/{progressionid}"},
        {L"ProgressionEndpoint", L"http://" + Globals::MetagameAddress + L"/progression"},
        {L"ProgressionConfigEndpoint", L"http://" + Globals::MetagameAddress + L"/progression/config"},
        {L"FindProgressionEndpoint", L"http://" + Globals::MetagameAddress + L"/progression/{accountid}"},
        {L"FindProgressionTrackEndpoint", L"http://" + Globals::MetagameAddress + L"/progression/{accountid}/{progressionid}"},
        {L"FindObjectiveEndpoint", L"http://" + Globals::MetagameAddress + L"/progression/objectives/{accountid}/{objectiveid}"},
        {L"FindObjectivesEndpoint", L"http://" + Globals::MetagameAddress + L"/progression/objectives/{accountid}"},
        {L"GrantProgressionWithObjectives", L"http://" + Globals::MetagameAddress + L"/progression/{accountid}"},
        {L"GrantProgressionEndpoint", L"http://" + Globals::MetagameAddress + L"/progression/{accountid}/{progressionid}/{amount}"},
        {L"ConfirmProgressionEndpoint", L"http://" + Globals::MetagameAddress + L"/progression/{accountid}/{progressionid}/{rank}/confirm/{kind}"},
        {L"GetBountiesConfigEndpoint", L"http://" + Globals::MetagameAddress + L"/bounty/game-data"},
        {L"GetBountiesEndpoint", L"http://" + Globals::MetagameAddress + L"/bounty/{accountid}"},
        {L"SetBountiesEndpoint", L"http://" + Globals::MetagameAddress + L"/bounty/{accountid}"},
        {L"GetPlayerJourneyEndpointServer", L"http://" + Globals::MetagameAddress + L"/pjm/{accountid}"},
        {L"GetPlayerJourneyEndpointClient", L"http://" + Globals::MetagameAddress + L"/pjm"},
        {L"SetPlayerJourneyEndpoint", L"http://" + Globals::MetagameAddress + L"/pjm/{accountid}"},
        {L"DeleteBountiesEndpoint", L"http://" + Globals::MetagameAddress + L"/bounty/delete/{accountid}"},
        {L"GetCooldownEndpoint", L"http://" + Globals::MetagameAddress + L"/cooldown/{accountid}"},
        {L"StartCooldownEndpoint", L"http://" + Globals::MetagameAddress + L"/cooldown/{accountid}/{cooldownid}"},
        {L"SetCooldownEndpoint", L"http://" + Globals::MetagameAddress + L"/cooldown/{accountid}"},
        {L"SetCooldownBatchEndpoint", L"http://" + Globals::MetagameAddress + L"/cooldown/batch/{accountid}"},
        {L"GetSeasonalEscalationEndpoint", L"http://" + Globals::MetagameAddress + L"/escalation/{season_id}/{account_id}"},
        {L"UpdateSeasonalEscalationEndpoint", L"http://" + Globals::MetagameAddress + L"/escalation/{season_id}/{account_id}"},
        {L"GameTuningEndpoint", L"http://" + Globals::MetagameAddress + L"/game_tuning/{blobid}"},
        {L"SelectedHuntPassEndpoint", L"http://" + Globals::MetagameAddress + L"/huntpass/{accountid}"},
        {L"TitleNewsEndpoint", L"http://" + Globals::MetagameAddress + L"/patcher-news/{environment}.json"},
        {L"LoginNewsEndpoint", L"http://" + Globals::MetagameAddress + L"/motd/"},
        {L"AfterHuntNewsEndpoint", L"http://" + Globals::MetagameAddress + L"/motd/trigger?event_name={eventname}"},
        {L"MailboxQueryEndpoint", L"http://" + Globals::MetagameAddress + L"/all/"},
        {L"MailboxQuerySurveyEndpoint", L"http://" + Globals::MetagameAddress + L"/survey/{surveyid}"},
        {L"MessageInboxReadEndpoint", L"http://" + Globals::MetagameAddress + L"/mailbox/markAsRead"},
        {L"MessageInboxDeletedEndpoint", L"http://" + Globals::MetagameAddress + L"/mailbox/markAsDeleted"},
        {L"MessageInboxClaimItemEndpoint", L"http://" + Globals::MetagameAddress + L"/mailbox/redeemParcel"},
        {L"MailboxSubmitSurveyEndpoint", L"http://" + Globals::MetagameAddress + L"/survey/responses"},
        {L"MailboxClaimSurveyRewardEndpoint", L"http://" + Globals::MetagameAddress + L"/survey/redeemReward"},
        {L"MailboxSurveyEndpoint", L"http://" + Globals::MetagameAddress + L"/survey"},
        {L"ExperimentalRealmValidationEndpoint", L"http://" + Globals::MetagameAddress + L"/experiment/validate"},
        {L"SanitizeEndpoint", L"http://" + Globals::MetagameAddress + L"/check"},
        {L"GuildEndpoint", L"http://" + Globals::MetagameAddress + L"/guild"},
        {L"GuildInvitesEndpoint", L"http://" + Globals::MetagameAddress + L"/guild/invites"},
        {L"FindGuildEndpoint", L"http://" + Globals::MetagameAddress + L"/guild/{guildid}"},
        {L"FindCharactersGuildEndpoint", L"http://" + Globals::MetagameAddress + L"/guild/member/{characterid}"},
        {L"GuildMemberEndpoint", L"http://" + Globals::MetagameAddress + L"/guild/member"},
        {L"GuildInviteEndpoint", L"http://" + Globals::MetagameAddress + L"/guild/invite"},
        {L"GuildViewCharacterInviteEndpoint", L"http://" + Globals::MetagameAddress + L"/guild/invite/member/{characterid}"},
        {L"GuildAcceptInviteEndpoint", L"http://" + Globals::MetagameAddress + L"/guild/invite/accept"},
        {L"GuildViewGuildInviteEndpoint", L"http://" + Globals::MetagameAddress + L"/guild/invite/guild"},
        {L"GuildLeaderEndpoint", L"http://" + Globals::MetagameAddress + L"/guild/leader"},
        {L"GuildCreateValidateEndpoint_v2", L"http://" + Globals::MetagameAddress + L"/guild/validate"},
        {L"GuildEndpoint_v2", L"http://" + Globals::MetagameAddress + L"/guild"},
        {L"GuildDisbandEndpoint_v2", L"http://" + Globals::MetagameAddress + L"/guild/{guildId}"},
        {L"GuildViewInvitesEndpoint_v2", L"http://" + Globals::MetagameAddress + L"/guild/invite/player"},
        {L"GuildInviteEndpoint_v2", L"http://" + Globals::MetagameAddress + L"/guild/invite/{accountId}"},
        {L"GuildInviteAcceptEndpoint_v2", L"http://" + Globals::MetagameAddress + L"/guild/invite/accept/{guild_invite_id}"},
        {L"GuildInviteDeclineEndpoint_v2", L"http://" + Globals::MetagameAddress + L"/guild/invite/{guild_invite_id}"},
        {L"GuildLeaveEndpoint_v2", L"http://" + Globals::MetagameAddress + L"/guild/player"},
        {L"GuildKickEndpoint_v2", L"http://" + Globals::MetagameAddress + L"/guild/player/{accountId}"},
        {L"GuildChangeRankEndpoint_v2", L"http://" + Globals::MetagameAddress + L"/guild/rank/{accountId}/{rank}"},
        {L"PartyEndpoint", L"http://" + Globals::MetagameAddress + L"/party"},
        {L"PartyStatusEndpoint", L"http://" + Globals::MetagameAddress + L"/party/status"},
        {L"PartyMemberEndpoint", L"http://" + Globals::MetagameAddress + L"/party/member"},
        {L"PartyKickMemberEndpoint", L"http://" + Globals::MetagameAddress + L"/party/member/{memberid}"},
        {L"PartyRemoveOfflineLeaderEndpoint", L"http://" + Globals::MetagameAddress + L"/party/leader/{leaderid}"},
        {L"PartyPromoteEndpoint", L"http://" + Globals::MetagameAddress + L"/party/member/promote/{memberId}"},
        {L"PartyInvitesEndpoint", L"http://" + Globals::MetagameAddress + L"/party/invites"},
        {L"PartyInviteEndpoint", L"http://" + Globals::MetagameAddress + L"/party/invite"},
        {L"PartyAcceptInviteEndpoint", L"http://" + Globals::MetagameAddress + L"/party/invite/accept/{inviteId}"},
        {L"PartyMemberSetConsoleSessionEndpoint", L"http://" + Globals::MetagameAddress + L"/party/console_session"},
        {L"PartyFinderCreateEndpoint", L"http://" + Globals::MetagameAddress + L"/party/finder/entry/create"},
        {L"PartyFinderEntryEndpoint", L"http://" + Globals::MetagameAddress + L"/party/finder/entry/{partyId}"},
        {L"PartyFinderJoinEndpoint", L"http://" + Globals::MetagameAddress + L"/party/finder/join/{partyId}"},
        {L"PartyFinderListEntriesEndpoint", L"http://" + Globals::MetagameAddress + L"/party/finder/entries"},
        {L"ExpectedPlayerStatusEndpoint", L"http://" + Globals::MetagameAddress + L"/candidate/player/alive"},
        {L"KeepAlivePlayerStatusEndpoint", L"http://" + Globals::MetagameAddress + L"/candidate/player/alive"},
        {L"StoreEndpointDev", L"http://" + Globals::MetagameAddress + L"/{tracking}#{path}"},
        {L"StoreEndpoint", L"http://" + Globals::MetagameAddress + L"/{tracking}#{path}"},
        {L"StoreInternationalEndpointDev", L"http://" + Globals::MetagameAddress + L"/{locale}/{tracking}#{path}"},
        {L"StoreInternationalEndpoint", L"http://" + Globals::MetagameAddress + L"/{locale}/{tracking}#{path}"},
        {L"StoreGetItemByTagEndpoint", L"http://" + Globals::MetagameAddress + L"/product/skus/public?requiredTags={tag}"},
        {L"StoreGetItemByIdEndpoint", L"http://" + Globals::MetagameAddress + L"/product/sku/{sku_id}"},
        {L"StorePurchaseItemEndpoint", L"http://" + Globals::MetagameAddress + L"/token/{currency}/{sku_id}"},
        {L"StorePurchaseItemConfirmEndpoint", L"http://" + Globals::MetagameAddress + L"/notification/{currency}?token={purchase_token}"},
        {L"StoreReconcileUrl", L"http://" + Globals::MetagameAddress + L"/reconcile"},
        {L"StoreBalancesEndpoint", L"http://" + Globals::MetagameAddress + L"/balance"},
        {L"SupportACreatorEndpoint", L"http://" + Globals::MetagameAddress + L"/creator"},
        {L"EntitlementsEndpoint", L"http://" + Globals::MetagameAddress + L"/entitlementsv2"},
        {L"GrantEntitlementEndpoint", L"http://" + Globals::MetagameAddress + L"/entitlementv2/{accountid}"},
        {L"RevokeEntitlementEndpoint", L"http://" + Globals::MetagameAddress + L"/entitlement/{accountid}/{entitlement}"},
        {L"ServiceSessionEndpoint", L"http://" + Globals::MetagameAddress + L"/ws/{accountid}"},
        {L"QueryUserPresenceEndpoint", L"http://" + Globals::MetagameAddress + L"/present/{accountid}"},
        {L"MatchmakingEndpoint", L"http://" + Globals::MetagameAddress},
        {L"TrackingEndpoint", L"http://" + Globals::MetagameAddress},
        {L"VoiceChatLoginEndpoint", L"http://" + Globals::MetagameAddress + L"/vivox/login"},
        {L"VoiceChatJoinPartyEndpoint", L"http://" + Globals::MetagameAddress + L"/vivox/join/party/{channel_type}"},
        {L"VoiceChatJoinGameEndpoint", L"http://" + Globals::MetagameAddress + L"/vivox/join/game/{game_id}/{channel_type}"},
        {L"VoiceChatJoinDebugEndpoint", L"http://" + Globals::MetagameAddress + L"/vivox/join/channel/{channel_id}/{channel_type}"},
        {L"PlatformPoolRegistrationEndpoint", L"http://" + Globals::MetagameAddress + L"/candidate/player/register"},
        {L"CheckCrossPlayProgressionEndpoint", L"http://" + Globals::MetagameAddress + L"/features/platform/{platform}"},
        {L"LeaderboardDisplayNameRefreshEndpoint", L"http://" + Globals::MetagameAddress + L"/profile/update"},
        {L"PhoenixStatusMessageEndpoint", L"http://" + Globals::MetagameAddress + L"/dauntless-status"},
        {L"TrialsLeaderboardsEndpoint", L"http://" + Globals::MetagameAddress + L"/trials/leaderboards"},
        {L"TrialsSoloLeaderboardsEndpoint", L"http://" + Globals::MetagameAddress + L"/trials/leaderboards/solo"},
        {L"TrialsSoloEntryEndpoint", L"http://" + Globals::MetagameAddress + L"/trials/leaderboards/solo/individual"},
        {L"TrialsGroupLeaderboardsEndpoint", L"http://" + Globals::MetagameAddress + L"/trials/leaderboards/group"},
        {L"TrialsGroupEntryEndpoint", L"http://" + Globals::MetagameAddress + L"/trials/leaderboards/group/individual"},
        {L"GetActiveLoadoutEndpoint", L"http://" + Globals::MetagameAddress + L"/loadout/{account_id}/{character_id}"},
        {L"GetAllLoadoutsEndpoint", L"http://" + Globals::MetagameAddress + L"/loadout/{account_id}/{character_id}/all"},
        {L"UpdateLoadoutSlotEndpoint", L"http://" + Globals::MetagameAddress + L"/loadout/{account_id}/{character_id}/{index}"},
        {L"UpdateLoadoutSlotSetActiveEndpoint", L"http://" + Globals::MetagameAddress + L"/loadout/{account_id}/{character_id}/active/{index}"},
        {L"UpdateLoadoutPersistentEndpoint", L"http://" + Globals::MetagameAddress + L"/loadout/{account_id}/{character_id}/persistent"},
        {L"UpdateActiveLoadoutSlotEndpoint", L"http://" + Globals::MetagameAddress + L"/loadout/{account_id}/{character_id}/active/{index}"},
        {L"UnlockAccountSlotEndpoint", L"http://" + Globals::MetagameAddress + L"/loadout/{account_id}/unlock/{num_slots}"},
        {L"UnlockCharacterSlotEndpoint", L"http://" + Globals::MetagameAddress + L"/loadout/{account_id}/{character_id}/unlock/{num_slots}"},
        {L"GetAccountSlotCountEndpoint", L"http://" + Globals::MetagameAddress + L"/loadout/{account_id}/slotcount"},
        {L"GetCharacterSlotCountEndpoint", L"http://" + Globals::MetagameAddress + L"/loadout/{account_id}/{character_id}/slotcount"},
        {L"PlayerInboxMessageEndpoint", L"http://" + Globals::MetagameAddress + L"/subscription"},
        {L"PlayerNewsletterSubscribeEndpoint", L"http://" + Globals::MetagameAddress + L"/subscription"},
        {L"PlayerNewsletterResendEndpoint", L"http://" + Globals::MetagameAddress + L"/subscription/verify/resend"},
        {L"BreadcrumbPlayerEndpoint", L"http://" + Globals::MetagameAddress + L"/breadcrumbs/{character_id}"},
        {L"EncounteredContentGetEndpoint", L"http://" + Globals::MetagameAddress + L"/encountered-content/{character_id}/{content_type}"},
        {L"EncounteredContentQueryEndpoint", L"http://" + Globals::MetagameAddress + L"/encountered-content/query/{character_id}"},
        {L"EncounteredContentUpdateEndpoint", L"http://" + Globals::MetagameAddress + L"/encountered-content/{character_id}"},
        {L"CohortsEndpoint", L"http://" + Globals::MetagameAddress + L"/playertreatments/{account_id}"},
        {L"GetEventStatsEndpoint", L"http://" + Globals::MetagameAddress + L"/eventstats/"},
        {L"IncrementEventStatsEndpoint", L"http://" + Globals::MetagameAddress + L"/eventstats/increment"},
        {L"LinkedSlayersInviteEndpoint", L"http://" + Globals::MetagameAddress + L"/slayerlink/invite"},
        {L"LinkedSlayersAllInvitesEndpoint", L"http://" + Globals::MetagameAddress + L"/slayerlink/invites"},
        {L"LinkedSlayersInviteAcceptDeclineEndpoint", L"http://" + Globals::MetagameAddress + L"/slayerlink/invite"},
        {L"LinkedSlayersInviteCancelEndpoint", L"http://" + Globals::MetagameAddress + L"/slayerlink/invite"},
        {L"LinkedSlayersDeleteAllInvitesEndpoint", L"http://" + Globals::MetagameAddress + L"/slayerlink/invites/{account_id}"},
        {L"LinkedSlayersAllLinksProgressEndpoint", L"http://" + Globals::MetagameAddress + L"/slayerlink/progress"},
        {L"LinkedSlayersAddLinkProgressEndpoint", L"http://" + Globals::MetagameAddress + L"/slayerlink/progress"},
        {L"LinkedSlayersAllLinkSlotsDataEndpoint", L"http://" + Globals::MetagameAddress + L"/slayerlink/links"},
        {L"LinkedSlayersDeleteInviteDataEndpoint", L"http://" + Globals::MetagameAddress + L"/slayerlink/link"},
        {L"LinkedSlayersSendRewardsEndpoint", L"http://" + Globals::MetagameAddress + L"/slayerlink/links/rewards"},
        {L"LinkedSlayersGetFriendsAvailabilityEndpoint", L"http://" + Globals::MetagameAddress + L"/slayerlink/availability"},
        {L"LinkedSlayersGetRewardsGrantEndpoint", L"http://" + Globals::MetagameAddress + L"/slayerlink/links/rewards/{account_id}/{slot}"},
        {L"LinkedSlayersSetEndTimeEndpoint", L"http://" + Globals::MetagameAddress + L"/slayerlink/links/endtime"},
        {L"LinkedSlayersSetRemainingTimeEndpoint", L"http://" + Globals::MetagameAddress + L"/slayerlink/links/timeleft"},
        {L"LinkedSlayersStatusEndpoint", L"http://" + Globals::MetagameAddress + L"/slayerlink/status_good"},
        {L"AccountCheckpointDebugEndpoint", L"http://" + Globals::MetagameAddress + L"/checkpoint/account/save"},
    };
}


__declspec(dllexport) const char* DummyLinkFunc() {
    return "mrow :3";
}

void MainThread() {
    while (!UWorld::GetWorld()) {
        if (Globals::AmServer) {
            Sleep(1000);
        }
        else {
            Sleep(1);
        }
    }

    Sleep(3 * 1000);

    if (!Globals::AmServer) {
        UEngine* Engine = UEngine::GetEngine();

        UInputSettings::GetDefaultObj()->ConsoleKeys[0].KeyName = UKismetStringLibrary::Conv_StringToName(L"F2");

        UObject* NewObject = UGameplayStatics::SpawnObject(Engine->ConsoleClass, Engine->GameViewport);

        Engine->GameViewport->ViewportConsole = static_cast<UConsole*>(NewObject);

        if (Globals::EnableLogging)
        std::cout << "Spawned UConsole!" << std::endl;
    }
    else {
        if (Globals::EnableLogging)
        std::cout << "UWorld is live!" << std::endl;

        BootLog("MainThread: UWorld live, setting DoListen=true");
        Globals::DoListen = true;
    }
}

static void AssignUEFString(FString* Dest, const std::wstring& Src) {
    if (!Dest) return;
    using FMemoryReallocFn = void* (*)(void*, size_t, uint32_t);
    // 1.4.3 verified: FMemory::Realloc(void*, SIZE_T, uint32) = RVA 0x1762C90 (FUN_141762c90)
    auto Realloc = reinterpret_cast<FMemoryReallocFn>(Globals::BaseAddress + 0x1762C90);
    if (Src.empty()) {
        if (Dest->CStr()) {
            Realloc(Dest->CStr(), 0, 0);
        }
        *Dest = FString(nullptr, 0, 0);
        return;
    }
    const int32_t Len = static_cast<int32_t>(Src.size() + 1);
    wchar_t* Buf = static_cast<wchar_t*>(Realloc(Dest->CStr(), static_cast<size_t>(Len) * sizeof(wchar_t), 0));
    memcpy(Buf, Src.c_str(), static_cast<size_t>(Len) * sizeof(wchar_t));
    *Dest = FString(Buf, Len, Len);
}

void* OrigGetDefaultMap = nullptr;

FString* GetGameDefaultMap(FString* a1) {
    FString* Ret = reinterpret_cast<FString*(*)(FString*)>(OrigGetDefaultMap)(a1);

    std::wstring FinalURL(Globals::MapPath);

    std::wstring BehemothPath(Globals::BehemothPath);

    if (!BehemothPath.contains(L"NO_BEHEMOTH")) {
        FinalURL += std::wstring(L"?MonsterClass=");
        FinalURL += std::wstring(BehemothPath);
    }

    std::wstring MatchmakerHuntId(Globals::MatchmakerHuntId);

    if (!MatchmakerHuntId.contains(L"NO_MM_HUNTID")) {
        FinalURL += std::wstring(L"?HuntId=");
        FinalURL += std::wstring(MatchmakerHuntId);
    }

    std::wstring ExpectedPlayers(Globals::ExpectedPlayerString);

    if (!ExpectedPlayers.contains(L"NO_EXPECTED_PLAYERS")) {
        FinalURL += std::wstring(L"?PlayerHuntIds=");
        FinalURL += std::wstring(ExpectedPlayers);
    }

    AssignUEFString(Ret, FinalURL);
    {
        static bool LoggedDefaultMap = false;
        if (!LoggedDefaultMap) {
            LoggedDefaultMap = true;
            std::string Narrow(FinalURL.begin(), FinalURL.end());
            std::string Line = "GetGameDefaultMap -> " + Narrow;
            BootLog(Line.c_str());
        }
    }

    //*Ret = L"ramsgate_01_persistent?game=/Game/Blueprints/BPGM_Archon_Prototype.BPGM_Archon_Prototype_C?MonsterClass=/Game/Monsters/mcrollin/mcbeaver_tutorial_bp.mcbeaver_tutorial_bp_C";

    //*Ret = L"/Game/Maps/islands/1705/dia_moss_triforce?MonsterClass=/Game/Monsters/mcrollin/mcbeaver_tutorial_bp.mcbeaver_tutorial_bp_C";
    //*Ret = L"/Game/Maps/islands/1705/dia_snow_big?MonsterClass=/Game/Monsters/mcrollin/mcbeaver_tutorial_bp.mcbeaver_tutorial_bp_C?HuntId=CR19_MatchmakerHunt_Beaver?PlayerHuntIds=GWOG-UID-1:CR19_PlayerHunt_Expedition_Island04,GWOG-UID-2:CR19_PlayerHunt_Expedition_Island04,GWOG-UID-3:CR19_PlayerHunt_Expedition_Island04?ZonePreset=0";
    //*Ret = L"/Game/Maps/ramsgate/ramsgate_01_persistent";
    //*Ret = L"/Game/Maps/islands/dojo/training_dojo_persistent";
    //*Ret = L"/Game/Maps/islands/1705/dia_moss_triforce?MonsterClass=/Game/Monsters/mcrollin/mcbeaver_tutorial_bp.mcbeaver_tutorial_bp_C";

    return Ret;
}

void* OrigGetCommandLine = nullptr;

const wchar_t* GetCommandLineHook() {
    return ServerCommandLine;
}

void* OrigServerBootCrash = nullptr;

void ServerBootCrash() {
    return;
}

void* OrigEncounterableSetup = nullptr;

void EncounterableSetupHook() {
    return;
}

HuntIdlePolicy HuntIdle;
CityIdlePolicy CityIdle;
bool IsPooledCity = false;

bool EnableWatchdog = true;

// Read-only counters for diagnostics; the net driver's internal tag is not a frame counter.
extern "C" {
    __declspec(dllexport) volatile unsigned long long DR_ServerTickCount = 0;
    __declspec(dllexport) volatile double DR_ServerSimulatedSeconds = 0;
    __declspec(dllexport) volatile unsigned long long DR_EngineMicros = 0;
    __declspec(dllexport) volatile unsigned long long DR_ReplicationMicros = 0;
}

void* OrigGameEngineTick = nullptr;

void GameEngineTickHook(UGameEngine* GameEngine, float DeltaTime, char CanRender) {
    // Network tick settings do not cap this injected per-frame replication loop.
    // Pace the dedicated game thread using real elapsed time, without a fixed timestep.
    static const int FrameLimit = [] {
        wchar_t Setting[32] = {};
        const auto Length = GetEnvironmentVariableW(L"DR_SERVER_MAX_FPS", Setting, 32);
        return ParseServerFrameLimit(Length < 32 ? Setting : nullptr);
    }();
    static auto PreviousTick = std::chrono::steady_clock::now();
    if (Globals::AmServer && FrameLimit > 0) {
        std::this_thread::sleep_until(PreviousTick + std::chrono::microseconds(1000000 / FrameLimit));
        PreviousTick = std::chrono::steady_clock::now();
    }

    if (IsPooledCity) {
        auto* World = UWorld::GetWorld();
        if (World && World->AuthorityGameMode && World->AuthorityGameMode->GameSession)
            World->AuthorityGameMode->GameSession->MaxPlayers = 20;
    }
    DR_TickStage = 1;
    DR_ServerTickCount = DR_ServerTickCount + 1;
    DR_ServerSimulatedSeconds = DR_ServerSimulatedSeconds + DeltaTime;
    const auto EngineStart = std::chrono::steady_clock::now();
    reinterpret_cast<void(*)(UGameEngine*, float, char)>(OrigGameEngineTick)(GameEngine, DeltaTime, CanRender);
    DR_EngineMicros += std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - EngineStart).count();

    {
        static bool LoggedFirstTick = false;
        static UNetDriver* LastLoggedNetDriver = nullptr;
        static auto NextTickStatusLog = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        auto* WorldNow = UWorld::GetWorld();
        auto* DriverNow = WorldNow ? WorldNow->NetDriver : nullptr;
        const auto NowLog = std::chrono::steady_clock::now();
        if (!LoggedFirstTick || DriverNow != LastLoggedNetDriver || NowLog >= NextTickStatusLog) {
            LoggedFirstTick = true;
            LastLoggedNetDriver = DriverNow;
            NextTickStatusLog = NowLog + std::chrono::seconds(10);
            char TickLine[256];
            snprintf(TickLine, sizeof(TickLine), "GameEngineTickHook tick=%llu dt=%.4f world=0x%llX netdriver=0x%llX gobjects=%d",
                DR_ServerTickCount, DeltaTime, (unsigned long long)WorldNow, (unsigned long long)DriverNow,
                SDK::UObject::GObjects->Num());
            BootLog(TickLine);
        }
    }

    TrialsSchedule::Tick();
    CellFusionTime::Tick();

    // Recover on the authoritative game thread before replicating this frame.
    FallRecovery::Tick(Globals::Listening ? Networking::NetDriver : nullptr, DeltaTime);

    if (Globals::Listening) {
        DR_TickStage = 2;
        const auto ReplicationStart = std::chrono::steady_clock::now();
        Networking::TickNetworking();
        DR_ReplicationMicros += std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - ReplicationStart).count();
        DR_TickStage = 3;
    }

    if (Globals::DoListen) {
        Globals::DoListen = false;
        Globals::Listening = Networking::Listen(GameEngine, Globals::Port);
    }

    UpdateConnectedPlayerSnapshot();

    if (Globals::Listening && Networking::NetDriver) {
        bool HasConnection = false;
        int ActiveConnections = 0;

        for (UNetConnection* Connection : Networking::NetDriver->ClientConnections) {
            // Pending (2) and open (3) connections protect clients still loading.
            if (Connection && (*(uint32_t*)((uintptr_t)Connection + 0x134) == 2
                || *(uint32_t*)((uintptr_t)Connection + 0x134) == 3)) {
                HasConnection = true;
                ++ActiveConnections;
            }
        }

        static auto PreviousIdleCheck = std::chrono::steady_clock::now();
        const auto IdleNow = std::chrono::steady_clock::now();
        const double Elapsed = std::chrono::duration<double>(IdleNow - PreviousIdleCheck).count();
        PreviousIdleCheck = IdleNow;
        if (IsPooledCity) {
            static auto NextOccupancyWrite = IdleNow;
            if (IdleNow >= NextOccupancyWrite) {
                NextOccupancyWrite = IdleNow + std::chrono::seconds(1);
                wchar_t Directory[32768] = {};
                const auto Length = GetEnvironmentVariableW(L"GAMESERVER_READY_DIR", Directory, 32768);
                if (Length > 0 && Length < 32768) {
                    const auto File = std::filesystem::path(Directory) / (L"city-occupancy-" + std::to_wstring(GetCurrentProcessId()) + L".txt");
                    const auto Temporary = std::filesystem::path(File.wstring() + L".tmp");
                    { std::ofstream Output(Temporary); Output << GetCurrentProcessId() << " " << ActiveConnections << "\n"; }
                    MoveFileExW(Temporary.c_str(), File.c_str(), MOVEFILE_REPLACE_EXISTING);
                }
            }
        }
        const bool IdleExpired = IsPooledCity ? CityIdle.Advance(Elapsed, HasConnection)
            : EnableWatchdog && HuntIdle.Advance(Elapsed, HasConnection);
        if (IdleExpired) {
            std::cout << "Hunt idle timeout on port " << Globals::Port << std::endl;
            DR_WriteDiagnostic("idle_timeout\n", 13);
            // This is an injected DLL in a multithreaded UE process. CRT exit runs
            // teardown while engine threads still use its state, hanging/crashing.
            // Only empty temporary worlds reach here; end the whole process without DLL teardown.
            TerminateProcess(GetCurrentProcess(), 0);
            return;
        }

        for (UNetConnection* Conn : Networking::NetDriver->ClientConnections) {
            if (!Conn || !Conn->PlayerController || !Conn->PlayerController->Pawn)
                continue;
            auto* Pawn = Conn->PlayerController->Pawn;
            if (!Pawn->IsA(ABP_PlayerCharacter_C::StaticClass()) || Pawn->IsActorBeingDestroyed())
                continue;
            static_cast<ABP_PlayerCharacter_C*>(Pawn)->TickStamina(ECityExecFilter::Both, ERemoteExecFilter::All);
        }
    }
}

void* OrigFixupNetworkNotify = nullptr;

// 1.4.3 verified: UIpNetDriver::TickDispatch(float DeltaTime) = RVA 0x4DD670 (FUN_1404dd670)
// NetDriver->Notify is at +0x208; UWorld's FNetworkNotify subobject is at (uint8_t*)World + 0x28.
void FixupNetworkNotifyHook(void* a1, float DeltaTime) {
    if (UWorld* World = UWorld::GetWorld()) {
        *reinterpret_cast<void**>(reinterpret_cast<uintptr_t>(a1) + 0x208) =
            reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(World) + 0x28);
    }

    reinterpret_cast<void(*)(void*, float)>(OrigFixupNetworkNotify)(a1, DeltaTime);
}

void* OrigProcessRequest = nullptr;

char ProcessRequest(void* Request) {
    // 1.4.3 verified: FCurlHttpRequest::SetHeader = RVA 0x1FFC7B0 (vtable 0x1441e2110 + 0x78)
    const auto SetHeader = reinterpret_cast<void(*)(void*, FString*, FString*)>(Globals::BaseAddress + 0x1FFC7B0);
    if (Globals::ServerAPIKey) {
        FString APIHeader(L"x-undaunted-gameserver-apikey");
        FString APIKey(Globals::ServerAPIKey);
        SetHeader(Request, &APIHeader, &APIKey);
    }

    const auto& SessionId = WorkerGameSessionId();
    if (!SessionId.empty()) {
        const auto Snapshot = ConnectedPlayers.Read(GetTickCount64());
        FString SessionHeader(L"x-dauntless-game-session-id");
        FString SessionValue(SessionId.c_str());
        FString ConnectedHeader(L"x-dauntless-connected-player-ids");
        FString ConnectedValue(Snapshot.c_str());
        SetHeader(Request, &SessionHeader, &SessionValue);
        // Clear a previous value on a reused/retried HTTP request too. Empty is
        // deliberately invalid JSON and means unknown, while [] means empty.
        SetHeader(Request, &ConnectedHeader, &ConnectedValue);
    }

    return reinterpret_cast<char(*)(void*)>(OrigProcessRequest)(Request);
}

enum EFunctionCallspace : uint32_t
{
    /** This function call should be absorbed (ie client side with no authority) */
    Absorbed = 0x0,
    /** This function call should be called remotely via its net driver */
    Remote = 0x1,
    /** This function call should be called locally */
    Local = 0x2
};

void* OrigGetActorCallspace = nullptr;

EFunctionCallspace GetActorCallspace(AActor* Actor, UFunction* Function, void* Stack) {
    if (Function->GetFullName().contains("Ammo")) {
        std::cout << Actor->GetFullName() << " - " << Function->GetFullName() << std::endl;
    }

    return reinterpret_cast<EFunctionCallspace(*)(AActor*, UFunction*, void*)>(OrigGetActorCallspace)(Actor, Function, Stack);
}

void* OrigPostLogin = nullptr;

void ProcessEventHook(UObject* Object, UFunction* Function, void* Parms);
static void* OrigProcessEvent = nullptr;
static bool ProcessEventServerHooked = false;

static void InstallRuntimeProcessEventServerHook(UObject* Object) {
    if (ProcessEventServerHooked || !Object) return;
    void** VTable = *reinterpret_cast<void***>(Object);
    void* Target = VTable[0x42];
    if (!Target) return;
    if (MH_CreateHook(Target, reinterpret_cast<void*>(ProcessEventHook), &OrigProcessEvent) == MH_OK) {
        MH_EnableHook(Target);
        ProcessEventServerHooked = true;
    }
}

void PostLoginHook(void* a1, AArchonPlayerController* a2) {
    {
        char Line[160];
        snprintf(Line, sizeof(Line), "PostLoginHook: GameMode=0x%llX PC=0x%llX", (unsigned long long)a1, (unsigned long long)a2);
        BootLog(Line);
    }
    InstallRuntimeProcessEventServerHook(reinterpret_cast<UObject*>(a2));
    reinterpret_cast<void(*)(void*, void*)>(OrigPostLogin)(a1, a2);
}

void* OrigHasFinishedLoading = nullptr;

// 1.4.3: UObject::ProcessEvent lives at vtable slot 0x42 (SDK::Offsets::ProcessEventIdx).
// Install the client ProcessEvent hook lazily from the first live UObject we see,
// instead of relying on an unverified 1.4.4 RVA.
void ProcessEventClientHook(UObject* Object, UFunction* Function, void* Parms);
static void* OrigProcessEventClient = nullptr;
static bool ProcessEventClientHooked = false;

static void InstallRuntimeProcessEventClientHook(UObject* Object) {
    if (ProcessEventClientHooked || !Object) return;
    void** VTable = *reinterpret_cast<void***>(Object);
    void* Target = VTable[0x42];
    if (!Target) return;
    if (MH_CreateHook(Target, reinterpret_cast<void*>(ProcessEventClientHook), &OrigProcessEventClient) == MH_OK) {
        MH_EnableHook(Target);
        ProcessEventClientHooked = true;
    }
}

bool HasFinishedLoadingHook(UObject* a1) {
    // Runtime ProcessEvent hook temporarily disabled for isolation.
    // InstallRuntimeProcessEventClientHook(a1);
    bool Ret = reinterpret_cast<bool(*)(UObject*)>(OrigHasFinishedLoading)(a1);

    if (!Ret) {
        // 1.4.3: avoid SDK GetFullName (1.4.4 GObjects/GNames offsets).
        return true;
    }

    return Ret;
}

void* OrigIsNetReady = nullptr;

bool IsNetReadyHook() {
    return true;
}

void* OrigSetReplicationDriver = nullptr;

void SetReplicationDriverHook(UNetDriver* NetDriver, UReplicationDriver* RepDriver) {
    return reinterpret_cast<void(*)(UNetDriver*, UReplicationDriver*)>(OrigSetReplicationDriver)(NetDriver, nullptr);
}

void* OrigGetNetDriverInternal = nullptr;

UNetDriver* GetNetDriverInternalHook(void* a1, void* a2) {
    UNetDriver* NetDriver = reinterpret_cast<UNetDriver* (*)(void*, void*)>(OrigGetNetDriverInternal)(a1, a2);

    if (!NetDriver) {
        NetDriver = Networking::NetDriver;
    }

    return NetDriver;
}

void* OrigIsLevelInitForActor = nullptr;

// 1.4.3 verified: UNetConnection::ClientHasInitializedLevelFor(const AActor*) = RVA 0x2B243A0 (FUN_142b243a0)
bool IsLevelInitForActorHook(void* a1, void* a2) {
    bool Result = reinterpret_cast<bool (*)(void*, void*)>(OrigIsLevelInitForActor)(a1, a2);

    if (!Result) {
        return true;
    }

    return Result;
}

void* OrigGetStartSpot = nullptr;

// 0x1368660 is Phoenix's GetPlayerStartForPlayer: it filters AArchonPlayerStart::GroupName and
// selects with AArchonPlayerState::PlayerStartSlot. Do not replace it with the first global
// APlayerStart: that can select a start from the wrong group/world and breaks fall/respawn recovery.
static UWorld* GetObjectWorld(UObject* Object) {
    for (UObject* Current = Object; Current; Current = Current->Outer) {
        if (Current->IsA(SDK::UWorld::StaticClass()))
            return static_cast<UWorld*>(Current);
    }

    return nullptr;
}

static AArchonPlayerStart* PickPlayerStartFallback(AArchonPlayerState* PlayerState, const FName& StartGroup, bool MatchGroup) {
    UWorld* PlayerWorld = GetObjectWorld(PlayerState);
    std::vector<AArchonPlayerStart*> Candidates;

    for (int i = 0; i < SDK::UObject::GObjects->Num(); i++) {
        SDK::UObject* Obj = SDK::UObject::GObjects->GetByIndex(i);
        if (!Obj || Obj->IsDefaultObject() || !Obj->IsA(SDK::AArchonPlayerStart::StaticClass()))
            continue;

        auto* Start = static_cast<AArchonPlayerStart*>(Obj);
        if (PlayerWorld && GetObjectWorld(Start) != PlayerWorld)
            continue;
        if (MatchGroup && Start->GroupName != StartGroup)
            continue;

        Candidates.push_back(Start);
    }

    if (Candidates.empty())
        return nullptr;

    const int32 Slot = PlayerState ? PlayerState->PlayerStartSlot : -1;
    const size_t Index = Slot >= 0 ? static_cast<size_t>(Slot) % Candidates.size() : 0;
    return Candidates[Index];
}

AArchonPlayerStart* GetStartSpotHook(AArchonPlayerState* PlayerState, FName StartGroup) {
    using GetPlayerStartForPlayerFn = AArchonPlayerStart* (*)(AArchonPlayerState*, FName);
    auto* Start = reinterpret_cast<GetPlayerStartForPlayerFn>(OrigGetStartSpot)(PlayerState, StartGroup);
    if (Start) {
        FallRecovery::RememberStart(PlayerState, Start);
        return Start;
    }

    Start = PickPlayerStartFallback(PlayerState, StartGroup, true);
    if (!Start)
        Start = PickPlayerStartFallback(PlayerState, StartGroup, false);

    if (Globals::EnableLogging) {
        if (Start) {
            std::cout << "Native player-start selection returned null; fallback group="
                      << StartGroup.ToString() << " slot="
                      << (PlayerState ? PlayerState->PlayerStartSlot : -1) << " -> "
                      << Start->GetFullName() << std::endl;
        } else {
            std::cout << "No player start found for group=" << StartGroup.ToString()
                      << " slot=" << (PlayerState ? PlayerState->PlayerStartSlot : -1) << std::endl;
        }
    }

    FallRecovery::RememberStart(PlayerState, Start);
    return Start;
}

bool ServerTryActivateAbilityInternal(UAbilitySystemComponent* Component, FGameplayAbilitySpecHandle& AbilityHandle, bool InputPressed, FPredictionKey& PredictionKey, FGameplayEventData* TriggerEventData) {
    if(InputPressed)
        Component->ServerSetInputPressed(AbilityHandle);

    void* InstancedAbility = nullptr;

    // 1.4.3 verified: UAbilitySystemComponent::InternalTryActivateAbility = RVA 0xC075E0 (FUN_140c075e0)
    bool Activated = reinterpret_cast<bool(*)(UAbilitySystemComponent*, uint32_t, FPredictionKey*, void**, void*, FGameplayEventData*)>(Globals::BaseAddress + 0xC075E0)(Component, AbilityHandle.Handle, &PredictionKey, &InstancedAbility, nullptr, TriggerEventData);

    if (!Activated && InputPressed)
        Component->ServerSetInputReleased(AbilityHandle);

    return Activated;
}

void* OrigMakeDoDamage = nullptr;

bool MakeDoDamageHook(void* a1, void* a2, void* a3) {
    *(uint8_t*)((uintptr_t)a1 + 0x57C) = 1;

    return true;
}

#include <fstream>

static bool IsPurchasableTonic(const UEquipmentItemViewModel* Item) {
    if (!Item || Item->PurchaseItemId.ToString() != "CURRENCY_NOTES" || Item->PurchaseCost <= 0 || Item->MaxCanPurchase <= 0)
        return false;

    const std::string Id = Item->ItemId.ToString();
    return Id == "QI_ATTACK_SPEED_POTION"
        || Id == "QI_DAMAGE_BLOCK_POTION"
        || Id == "QI_DAMAGE_ENRAGEBONUS_POTION"
        || Id == "QI_EXPOSE_POTION"
        || Id == "QI_LANTERN_POTION"
        || Id == "QI_LIFESTEAL_AOE_POTION"
        || Id == "QI_STAGGER_POTION"
        || Id == "QI_STAMINA_POTION_00";
}

static bool IsPotionPurchaseQuestOpen() {
    for (int i = 0; i < SDK::UObject::GObjects->Num(); i++) {
        SDK::UObject* Obj = SDK::UObject::GObjects->GetByIndex(i);
        if (!Obj || Obj->IsDefaultObject() || !Obj->IsA(SDK::UQuestSystemComponent::StaticClass()))
            continue;

        auto* QuestSystem = static_cast<UQuestSystemComponent*>(Obj);
        for (UQuest* Quest : QuestSystem->GetAllQuests()) {
            if (!Quest || Quest->GetId().ToString() != "CR19_S5_Q2C2_Bosun_PotionPurchase")
                continue;

            const EQuestStatus Status = Quest->GetStatus();
            return Status == EQuestStatus::Accepted
                || Status == EQuestStatus::Redeemable
                || Status == EQuestStatus::Redeemed
                || Status == EQuestStatus::Available;
        }
    }

    return false;
}

// #include "GrannyPurchaseTabs.h"  // 1.4.3 QoL stub
#include "CreatorRewardRefresh.h"


void ProcessEventClientHook(UObject* Object, UFunction* Function, void* Parms) {

    RamsStorePilot::Scope RamsScope(Object, Function, Parms);
    reinterpret_cast<void(*)(UObject*, UFunction*, void*)>(OrigProcessEventClient)(Object, Function, Parms);

    TrialsSchedule::Tick();
    CellFusionTime::Tick();
    AutoPressStart::OnProcessEvent(Object, Function);
    DualSenseIcons::OnProcessEvent();
    // 1.4.3: NoPlatinumPrice disabled
    // 1.4.3: GrannyPurchaseTabs disabled
    CreatorRewardRefresh::OnProcessEvent(Object, Function);



    DeveloperStyle::OnProcessEvent(Object, Function);

    static UFunction* CanPurchase = nullptr;
    if (Function == CanPurchase || (!CanPurchase && Function && Function->GetFullName().contains("EquipmentItemViewModel.CanPurchase"))) {
        CanPurchase = Function;

        auto* Item = Object && Object->IsA(UEquipmentItemViewModel::StaticClass())
            ? static_cast<UEquipmentItemViewModel*>(Object)
            : nullptr;
        auto* Purchase = static_cast<Params::EquipmentItemViewModel_CanPurchase*>(Parms);

        // 1.4.4 gates every normal tonic purchase on CR19_S5_Q2C2_Bosun_PotionPurchase.
        // Revived can leave that child quest Available while the vendor screen is already open.
        // Preserve the retail price/affordability gate and only relax this one quest-state mismatch.
        if (Purchase && !Purchase->ReturnValue && IsPurchasableTonic(Item) && IsPotionPurchaseQuestOpen())
            Purchase->ReturnValue = true;
    }
}

static int NumTimesOnAirshipUpdated = 0;
bool DidDoTravelReset = false;

void ProcessEventHook(UObject* Object, UFunction* Function, void* Parms) {
    // This hook is installed only in game servers. Never inspect RPC arguments
    // or infer bans from timing, movement corrections, or server-side calls.
    if (Function && (static_cast<uint32_t>(Function->FunctionFlags) & static_cast<uint32_t>(EFunctionFlags::NetServer))) {
        static thread_local std::map<UFunction*, bool> GuardDecisions;
        auto [Entry, Inserted] = GuardDecisions.try_emplace(Function, false);
        if (Inserted) {
            const auto Name = Function->GetFullName();
            Entry->second = IsBlockedServerRpc(Name);
            if (Entry->second) {
                // At most once per denied function/thread; no arguments or identities.
                const auto Line = "security_rpc_blocked function=" + Name + "\n";
                DR_WriteDiagnostic(Line.c_str(), static_cast<DWORD>(Line.size()));
            }
        }
        if (Entry->second) return;
    }
    static UFunction* ServerTryActivateAbilityWithEventData = nullptr;
    static UFunction* ServerTryActivateAbility = nullptr;

    if (Function == ServerTryActivateAbilityWithEventData || (!ServerTryActivateAbilityWithEventData && Function->GetFullName().contains("ServerTryActivateAbilityWithEventData"))) {
        ServerTryActivateAbilityWithEventData = Function;

        Params::AbilitySystemComponent_ServerTryActivateAbilityWithEventData* ActivateAbilityParams = (Params::AbilitySystemComponent_ServerTryActivateAbilityWithEventData*)Parms;

        ServerTryActivateAbilityInternal((UAbilitySystemComponent*)Object, ActivateAbilityParams->AbilityToActivate, ActivateAbilityParams->InputPressed, ActivateAbilityParams->PredictionKey, &ActivateAbilityParams->TriggerEventData);
        // Replaces the native RPC handler; forwarding would activate it twice.
        return;
    }
    else if (Function == ServerTryActivateAbility || (!ServerTryActivateAbility && Function->GetFullName().contains("ServerTryActivateAbility"))) {
        ServerTryActivateAbility = Function;

        Params::AbilitySystemComponent_ServerTryActivateAbility* ActivateAbilityParams = (Params::AbilitySystemComponent_ServerTryActivateAbility*)Parms;

        ServerTryActivateAbilityInternal((UAbilitySystemComponent*)Object, ActivateAbilityParams->AbilityToActivate, ActivateAbilityParams->InputPressed, ActivateAbilityParams->PredictionKey, nullptr);
        // Replaces the native RPC handler; forwarding would activate it twice.
        return;
    }

    reinterpret_cast<void(*)(UObject*, UFunction*, void*)>(OrigProcessEvent)(Object, Function, Parms);
}

void* OrigConfigCacheIniGetString = nullptr;

// 1.4.3 verified: FConfigCacheIni::GetString = RVA 0x17CEAE0 (FUN_1417ceae0)
bool ConfigCacheInitGetStringHook(void* a1, const wchar_t* Section, const wchar_t* Key, FString* Value, FString* Filename) {
    EvalEndpointMap();

    if (Key && Value && EndpointMap.contains(Key)) {
        auto& Endpoint = EndpointMap.at(Key);
        RamsStoreProtocol::Mark(Key, Endpoint, RamsStorePilot::Enabled);
        AssignUEFString(Value, Endpoint);

        return true;
    }

    // Dedicated servers only override Phoenix endpoints; leave other subsystem settings intact.
    if (Globals::AmServer)
        return reinterpret_cast<bool(*)(void*, const wchar_t*, const wchar_t*, FString*, FString*)>(OrigConfigCacheIniGetString)(a1, Section, Key, Value, Filename);

    if (Section && Key && Value) {
        std::wstring SectionStr(Section);
        if (SectionStr.contains(L"Mcp") && !SectionStr.contains(L"XMPP")) {
            std::wstring KeyStr(Key);
            if (KeyStr == L"protocol" || KeyStr == L"Protocol") {
                AssignUEFString(Value, L"http");
                return true;
            }

            if (KeyStr == L"Domain" || KeyStr == L"RedirectUrl") {
                AssignUEFString(Value, Globals::MetagameAddress);
                return true;
            }
        }
    }
    
    return reinterpret_cast<bool(*)(void* a1, const wchar_t* Section, const wchar_t* Key, FString * Value, FString * Filename)>(OrigConfigCacheIniGetString)(a1, Section, Key, Value, Filename);
}

// 1.4.3 config wrapper hook: FUN_140784330 (RVA 0x784330).
// Signature: void(this, FString* Section, const wchar_t* Key, FString* OutValue).
static void* OrigConfigWrapper = nullptr;

void ConfigCacheWrapperHook(void* a1, FString* Section, const wchar_t* Key, FString* OutValue) {
    BootLog("ConfigCacheWrapperHook entered");
    EvalEndpointMap();

    if (Key && EndpointMap.contains(Key)) {
        const auto& Endpoint = EndpointMap.at(Key);
        *OutValue = FString(Endpoint.c_str());
        BootLog("ConfigCacheWrapperHook override hit");
        return;
    }

    if (Section && Key && OutValue && OrigConfigWrapper) {
        reinterpret_cast<void(*)(void*, FString*, const wchar_t*, FString*)>(OrigConfigWrapper)(a1, Section, Key, OutValue);
    }
}

void* OrigGetEscalationSeason = nullptr;

bool GetEscalationSeason(UHuntCatalog* a1, FString* HuntID, FHunt_UnlockInfo* UnlockInfo, FHunt_UnlockInfo* AltUnlockInfo, AArchonPlayerController* PC) { // TODO: Fixup scheduling & Player leveling so this hack isn't necessary
    // The Trials screen shows the first unlocked weekly row, so only this week's row may pass.
    bool IsTrialRow = false;
    const bool TrialRowUnlocked = TrialsSchedule::IsTrialRowUnlocked(HuntID->ToString(), PC, IsTrialRow);
    if (IsTrialRow)
        return TrialRowUnlocked;

    if (HuntID->ToString().contains("Arena") || (HuntID->ToString().contains("Esca") && !HuntID->ToString().contains("Mint"))) {
        return true;
    }

    return reinterpret_cast<bool(*)(UHuntCatalog * a1, FString * HuntID, FHunt_UnlockInfo * UnlockInfo, FHunt_UnlockInfo * AltUnlockInfo, AArchonPlayerController * PC)>(OrigGetEscalationSeason)(a1, HuntID, UnlockInfo, AltUnlockInfo, PC);
}

void* OrigGetTrackProgress = nullptr;

__int64 GetTrackProgress(void* a1, FName* a2, void* a3) {
    if (a2) {
        std::cout << a2->ToString() << std::endl;
    }

    return 9999999;
}

// Set to 0 to drop the EAC client init hook below (and its two lines in InitClientHooks).
#define DR_SKIP_EAC_CLIENT_INIT 1

#if DR_SKIP_EAC_CLIENT_INIT
void* OrigEACClientInit = nullptr;

// The EAC client plugin's init (the function that checks -NoEAC). It still ends up in
// CreateGameClient, which fails and leaves the "Failed to create IGameClient instance!" popup.
// Doing nothing here is the same as its own -NoEAC exit.
void EACClientInitHook(void* a1) {
}
#endif

//__int64 *__fastcall sub_141428060(__int64 a1, __int64 *a2, unsigned __int8 a3, char a4)

void InitClientHooks() {
    BootLog("InitClientHooks start");
    MH_Initialize();
    // 1.4.3: optional QoL byte-pattern patches disabled until their offsets are verified.
    // GrannyPurchaseTabs::Install(Globals::BaseAddress);
    // RamsStorePilot::Install(Globals::BaseAddress);

    // DualSense::Install();  // disabled on 1.4.3: unverified runtime patching
    // DualSenseIcons::Install(Globals::BaseAddress);

#if DR_SKIP_EAC_CLIENT_INIT
    BootLog("before MH_CreateHook EAC");
    MH_CreateHook((void*)(Globals::BaseAddress + 0xA7F5C0), EACClientInitHook, &OrigEACClientInit);
    BootLog("after MH_CreateHook EAC");
    MH_EnableHook((void*)(Globals::BaseAddress + 0xA7F5C0));
#endif

    // 1.4.3 high-confidence mapping (1.4.4 0x1528000 -> 1.4.3 0x102BF80).
    BootLog("before MH_CreateHook HasFinishedLoading");
    MH_CreateHook((void*)(Globals::BaseAddress + 0x102BF80), reinterpret_cast<void*>(HasFinishedLoadingHook), &OrigHasFinishedLoading);
    BootLog("after MH_CreateHook HasFinishedLoading");
    MH_EnableHook((void*)(Globals::BaseAddress + 0x102BF80));

    // 1.4.3 verified: FConfigCacheIni::GetString = RVA 0x17CEAE0 (FUN_1417ceae0).
    BootLog("before MH_CreateHook ConfigCacheIni::GetString (client)");
    {
        void* Target = (void*)(Globals::BaseAddress + 0x17CEAE0);
        MH_STATUS S = MH_CreateHook(Target, reinterpret_cast<void*>(ConfigCacheInitGetStringHook), &OrigConfigCacheIniGetString);
        BootLog(S == MH_OK ? "client ConfigCacheIni::GetString hook created" : "client ConfigCacheIni::GetString hook FAILED");
        if (S == MH_OK) {
            S = MH_EnableHook(Target);
            BootLog(S == MH_OK ? "client ConfigCacheIni::GetString hook enabled" : "client ConfigCacheIni::GetString enable FAILED");
        }
    }
    BootLog("InitClientHooks end");

    // MH_CreateHook((void*)(Globals::BaseAddress + 0xFF1000), GetEscalationSeason, &OrigGetEscalationSeason);

    // MH_EnableHook((void*)(Globals::BaseAddress + 0xFF1000));

    //

    //1469E00

    //MH_CreateHook((void*)(Globals::BaseAddress + 0x1469E00), GetTrackProgress, &OrigGetTrackProgress);

    //MH_EnableHook((void*)(Globals::BaseAddress + 0x1469E00));


    //MH_CreateHook((void*)(Globals::BaseAddress + 0x347E110), IsNetReadyHook, &OrigIsNetReady);

    //MH_EnableHook((void*)(Globals::BaseAddress + 0x347E110));

    // ProcessEventClientHook disabled for isolation; correct 1.4.3 RVA is 0x19EE800.
    // BootLog("before MH_CreateHook ProcessEvent");
    // MH_CreateHook((void*)(Globals::BaseAddress + 0x19EE800), reinterpret_cast<void*>(ProcessEventClientHook), &OrigProcessEventClient);
    // BootLog("after MH_CreateHook ProcessEvent");
    // MH_EnableHook((void*)(Globals::BaseAddress + 0x19EE800));

   // MH_CreateHook((void*)(Globals::BaseAddress + 0x3077710), GetActorCallspace, &OrigGetActorCallspace);

   // MH_EnableHook((void*)(Globals::BaseAddress + 0x3077710));
}

void* OrigSprint = nullptr;

bool SprintHook(uintptr_t a1, uintptr_t a2) { //char __fastcall UArchonStaminaComponent_TryConsumeStamina_Native(__int64 a1, __int64 a2, char a3, char a4)    
    return true;
}

void* OrigNetModeHook = nullptr;

int NetModeHook(void* a1) { //char __fastcall UArchonStaminaComponent_TryConsumeStamina_Native(__int64 a1, __int64 a2, char a3, char a4)   
    return 1;
}

void InitServerHooks() {
    MH_Initialize();
    // 1.4.3: optional QoL byte-pattern patches disabled until their offsets are verified.
    // GrannyPurchaseTabs::Install(Globals::BaseAddress);
    Networking::InitChannelTracking(Globals::BaseAddress);

    // SYSTEM and service accounts do not inherit a launcher-generated Game.ini.
    Globals::MetagameAddress = L"127.0.0.1:61000";

    // 1.4.3 verified FConfigCacheIni::GetString (1.4.4 0x1D09D50 -> 1.4.3 0x17CEAE0)
    MH_CreateHook((void*)(Globals::BaseAddress + 0x17CEAE0), reinterpret_cast<void*>(ConfigCacheInitGetStringHook), &OrigConfigCacheIniGetString);
    MH_EnableHook((void*)(Globals::BaseAddress + 0x17CEAE0));

    // 1.4.3 verified UGameMapsSettings::GetGameDefaultMap (1.4.4 0x25A37C0 -> 1.4.3 0x1F0D9C0):
    // Reads UGameMapsSettings CDO +0x70 (GameDefaultMap), returns FString* allocated via FMemory::Realloc.
    BootLog("before MH_CreateHook GetGameDefaultMap");
    {
        void* Target = (void*)(Globals::BaseAddress + 0x1F0D9C0);
        MH_STATUS S = MH_CreateHook(Target, reinterpret_cast<void*>(GetGameDefaultMap), &OrigGetDefaultMap);
        BootLog(S == MH_OK ? "GetGameDefaultMap hook created" : "GetGameDefaultMap hook FAILED");
        if (S == MH_OK) {
            S = MH_EnableHook(Target);
            BootLog(S == MH_OK ? "GetGameDefaultMap hook enabled" : "GetGameDefaultMap enable FAILED");
        }
    }

    // FCommandLine::Get = FUN_1417cb6b0 (RVA 0x17CB6B0): zero-arg helper returning
    // the command-line buffer, called right before FParse::Param("NoEAC").
    BootLog("before MH_CreateHook GetCommandLine");
    MH_CreateHook((void*)(Globals::BaseAddress + 0x17CB6B0), reinterpret_cast<void*>(GetCommandLineHook), &OrigGetCommandLine);
    BootLog("after MH_CreateHook GetCommandLine");
    MH_EnableHook((void*)(Globals::BaseAddress + 0x17CB6B0));

    // 1.4.3 verified FCurlHttpRequest::ProcessRequest (1.4.4 0x28A76C0 -> 1.4.3 0x1FF9670)
    MH_CreateHook((void*)(Globals::BaseAddress + 0x1FF9670), reinterpret_cast<void*>(ProcessRequest), &OrigProcessRequest);
    MH_EnableHook((void*)(Globals::BaseAddress + 0x1FF9670));

    // 1.4.3 verified UIpNetDriver::TickDispatch (1.4.4 0x820120 -> 1.4.3 0x4DD670)
    MH_CreateHook((void*)(Globals::BaseAddress + 0x4DD670), reinterpret_cast<void*>(FixupNetworkNotifyHook), &OrigFixupNetworkNotify);
    MH_EnableHook((void*)(Globals::BaseAddress + 0x4DD670));

    // 1.4.3 verified UWorld::InternalGetNetMode (1.4.4 0x378BDA0 -> 1.4.3 0x2E8EC10)
    MH_CreateHook((void*)(Globals::BaseAddress + 0x2E8EC10), reinterpret_cast<void*>(NetModeHook), &OrigNetModeHook);
    MH_EnableHook((void*)(Globals::BaseAddress + 0x2E8EC10));

    // 1.4.3 verified GetNetDriverInternal (1.4.4 0x3078AF0 -> 1.4.3 0x27654A0)
    MH_CreateHook((void*)(Globals::BaseAddress + 0x27654A0), reinterpret_cast<void*>(GetNetDriverInternalHook), &OrigGetNetDriverInternal);
    MH_EnableHook((void*)(Globals::BaseAddress + 0x27654A0));

    // 1.4.3 verified UNetConnection::IsNetReady (1.4.4 0x347E110 -> 1.4.3 0x2B35390)
    MH_CreateHook((void*)(Globals::BaseAddress + 0x2B35390), reinterpret_cast<void*>(IsNetReadyHook), &OrigIsNetReady);
    MH_EnableHook((void*)(Globals::BaseAddress + 0x2B35390));

    // 1.4.3 verified UNetDriver::SetReplicationDriver (1.4.4 0x3491720 -> 1.4.3 0x2B6C770)
    MH_CreateHook((void*)(Globals::BaseAddress + 0x2B6C770), reinterpret_cast<void*>(SetReplicationDriverHook), &OrigSetReplicationDriver);
    MH_EnableHook((void*)(Globals::BaseAddress + 0x2B6C770));

    // 1.4.3 verified UNetConnection::ClientHasInitializedLevelFor (1.4.4 0x3458780 -> 1.4.3 0x2B243A0)
    MH_CreateHook((void*)(Globals::BaseAddress + 0x2B243A0), reinterpret_cast<void*>(IsLevelInitForActorHook), &OrigIsLevelInitForActor);
    MH_EnableHook((void*)(Globals::BaseAddress + 0x2B243A0));

    MH_CreateHook((void*)(Globals::BaseAddress + 0xE51230), PostLoginHook, &OrigPostLogin);
    MH_EnableHook((void*)(Globals::BaseAddress + 0xE51230));

    MH_CreateHook((void*)(Globals::BaseAddress + 0x102BF80), HasFinishedLoadingHook, &OrigHasFinishedLoading);
    MH_EnableHook((void*)(Globals::BaseAddress + 0x102BF80));

    // MH_CreateHook((void*)(Globals::BaseAddress + 0xFF1000), GetEscalationSeason, &OrigGetEscalationSeason);
    // MH_EnableHook((void*)(Globals::BaseAddress + 0xFF1000));

    // GetPlayerStartForPlayer: (1.4.4 0x1368660 -> 1.4.3 0xE55380).
    MH_CreateHook((void*)(Globals::BaseAddress + 0xE55380), GetStartSpotHook, &OrigGetStartSpot);
    MH_EnableHook((void*)(Globals::BaseAddress + 0xE55380));

    // 1.4.3 verified ServerBootCrash (1.4.4 0x2E4D7F0 -> 1.4.3 0x2588EA0):
    // Crash site in UArchonGameEngine::Init (+0xe58e6c -> +0x11d1182 -> +0x2588ea0)
    // dereferencing null RCX when GIsServer=1 / GIsClient=0.
    BootLog("before MH_CreateHook ServerBootCrash");
    {
        void* Target = (void*)(Globals::BaseAddress + 0x2588EA0);
        MH_STATUS S = MH_CreateHook(Target, reinterpret_cast<void*>(ServerBootCrash), &OrigServerBootCrash);
        BootLog(S == MH_OK ? "ServerBootCrash hook created" : "ServerBootCrash hook FAILED");
        if (S == MH_OK) {
            S = MH_EnableHook(Target);
            BootLog(S == MH_OK ? "ServerBootCrash hook enabled" : "ServerBootCrash enable FAILED");
        }
    }

    // 1.4.3 verified UEncounterableComponent::InitializeForPlayer (1.4.4 0x1658F90 -> 1.4.3 0x1159770):
    // Crashes at +0x111c8a0 reading [nullptr + 0x310] when loading Ramsgate in dedicated server mode.
    BootLog("before MH_CreateHook EncounterableSetup");
    {
        void* Target = (void*)(Globals::BaseAddress + 0x1159770);
        MH_STATUS S = MH_CreateHook(Target, reinterpret_cast<void*>(EncounterableSetupHook), &OrigEncounterableSetup);
        BootLog(S == MH_OK ? "EncounterableSetup hook created" : "EncounterableSetup hook FAILED");
        if (S == MH_OK) {
            S = MH_EnableHook(Target);
            BootLog(S == MH_OK ? "EncounterableSetup hook enabled" : "EncounterableSetup enable FAILED");
        }
    }

    // UGameEngine::Tick = FUN_1429e6510 (RVA 0x29E6510), called by UArchonGameEngine::Tick
    // at 0x140E59F30 (vtable slot 0x288) before tail-calling perf telemetry at 0x1411EB7F0.
    BootLog("before MH_CreateHook GameEngineTick");
    {
        void* Target = (void*)(Globals::BaseAddress + 0x29E6510);
        MH_STATUS S = MH_CreateHook(Target, reinterpret_cast<void*>(GameEngineTickHook), &OrigGameEngineTick);
        BootLog(S == MH_OK ? "GameEngineTick hook created" : "GameEngineTick hook FAILED");
        if (S == MH_OK) {
            S = MH_EnableHook(Target);
            BootLog(S == MH_OK ? "GameEngineTick hook enabled" : "GameEngineTick enable FAILED");
        }
    }

    // 1.4.3 verified byte patches for dedicated-server mode & LoadMap listen fixup:
    // 1) UEngine::LoadMap (FUN_142e2fc00) calls stubbed UWorld::Listen (0x14044b940 -> false) at RVA 0x2E3132B.
    //    Patch 5-byte CALL (E8 10 A6 61 FD) to MOV AL, 1; NOP; NOP; NOP (B0 01 90 90 90).
    {
        DWORD oldProtect = 0;
        uint8_t* ListenCall = (uint8_t*)(Globals::BaseAddress + 0x2E3132B);
        if (VirtualProtect(ListenCall, 5, PAGE_EXECUTE_READWRITE, &oldProtect)) {
            ListenCall[0] = 0xB0;
            ListenCall[1] = 0x01;
            ListenCall[2] = 0x90;
            ListenCall[3] = 0x90;
            ListenCall[4] = 0x90;
            VirtualProtect(ListenCall, 5, oldProtect, &oldProtect);
            BootLog("patched LoadMap UWorld::Listen at 0x2E3132B");
        }
    }

    // 2) Keep GIsServer (RVA 0x53A204A) = 1 and GIsClient (RVA 0x53A2049) = 0 across FEngineLoop::PreInit / Init.
    //    - PreInit 0x45C34E: C6 05 F5 5C F4 04 00  (MOV [GIsServer], 0)   -> immediate byte at 0x45C354 = 1
    //    - PreInit 0x45C35A: 44 88 2D E8 5C F4 04  (MOV [GIsClient], R13B)-> C6 05 E8 5C F4 04 00 (MOV [GIsClient], 0)
    //    - Init    0x457D25: 88 05 1E A3 F4 04     (MOV [GIsClient], AL)  -> 6x NOP
    //    - Init    0x457D32: 88 05 12 A3 F4 04     (MOV [GIsServer], AL)  -> 6x NOP
    {
        DWORD oldProtect = 0;
        uint8_t* PreInitPatch = (uint8_t*)(Globals::BaseAddress + 0x45C34E);
        if (VirtualProtect(PreInitPatch, 0x13, PAGE_EXECUTE_READWRITE, &oldProtect)) {
            PreInitPatch[6] = 0x01; // GIsServer = 1
            // 0x45C35A is +0x0C from 0x45C34E
            PreInitPatch[0x0C + 0] = 0xC6;
            PreInitPatch[0x0C + 1] = 0x05;
            PreInitPatch[0x0C + 2] = 0xE8;
            PreInitPatch[0x0C + 3] = 0x5C;
            PreInitPatch[0x0C + 4] = 0xF4;
            PreInitPatch[0x0C + 5] = 0x04;
            PreInitPatch[0x0C + 6] = 0x00; // GIsClient = 0
            VirtualProtect(PreInitPatch, 0x13, oldProtect, &oldProtect);
            BootLog("patched PreInit GIsServer/GIsClient at 0x45C34E/0x45C35A");
        }
        uint8_t* InitPatch = (uint8_t*)(Globals::BaseAddress + 0x457D25);
        if (VirtualProtect(InitPatch, 0x13, PAGE_EXECUTE_READWRITE, &oldProtect)) {
            for (int i = 0; i < 6; ++i) InitPatch[i] = 0x90;          // NOP 0x457D25 (GIsClient)
            for (int i = 0; i < 6; ++i) InitPatch[0x0D + i] = 0x90;   // NOP 0x457D32 (GIsServer)
            VirtualProtect(InitPatch, 0x13, oldProtect, &oldProtect);
            BootLog("patched EngineLoop::Init GIsServer/GIsClient at 0x457D25/0x457D32");
        }
    }

    // ProcessEventHook is installed lazily from the UObject vtable in PostLoginHook.
}
void Init() {

    Globals::AmServer = std::string(GetCommandLineA()).contains("-server");
    Globals::BaseAddress = (uintptr_t)GetModuleHandleA(nullptr);

    // 1.4.3 verified from FEngineLoop::PreInit (0x14045c34e/0x14045c35a) and UEngine::LoadMap (0x142e31301):
    // GIsClient = RVA 0x53A2049, GIsServer = RVA 0x53A204A.
    if (Globals::AmServer) {
        *(uint8_t*)(Globals::BaseAddress + 0x53A204A) = 0x1; // GIsServer
        *(uint8_t*)(Globals::BaseAddress + 0x53A2049) = 0x0; // GIsClient
    }

    // UC::FMemory::Init((void*)(Globals::BaseAddress + 0x1C8EE00));

    if (Globals::AmServer) {
        int NumArgs = 0;

        wchar_t** Args = CommandLineToArgvW(GetCommandLineW(), &NumArgs);

        if (NumArgs > 8) {
            Globals::ServerAPIKey = Args[1];
            Globals::Port = std::stoi(std::wstring(Args[2]));
            Globals::MapPath = Args[3];
            Globals::BehemothPath = Args[4];
            Globals::MatchmakerHuntId = Args[5];
            Globals::ExpectedPlayerString = Args[6];
            Globals::MyIpAndPort = Args[7];

            if (std::wstring(Globals::MapPath).contains(L"/ramsgate/ramsgate_01_persistent")) {
                wchar_t Pool[2] = {};
                IsPooledCity = GetEnvironmentVariableW(L"DR_RAMSGATE_POOL", Pool, 2) == 1 && Pool[0] == L'1';
                EnableWatchdog = false;
                Globals::EnableLogging = true;
            }
        }
        else {
            MessageBoxA(nullptr, "INVALID GAMESERVER ARGS", "INVALID GAMESERVER ARGS", 0);
            exit(0);
            return;
        }

        if (Globals::EnableLogging) {
            InitServerConsole();

            std::cout << "Welcome to Undaunted v" << UNDAUNTED_INTERNAL_VERSION << "!" << std::endl;
            std::cout << "prod. gwog :3" << std::endl;
            std::cout << "thanks to all who contributed in any way, you know who you are, dm me on discord if you want a named shoutout here :3" << std::endl;

            std::cout << "Running as a server!" << std::endl;
        }

        DR_InitDiagnostics();
        ConfigureServerLocale();
        const char* NumericLocale = setlocale(LC_NUMERIC, nullptr);
        if (NumericLocale && strcmp(NumericLocale, "C") == 0) {
            constexpr char LocaleReady[] = "server_locale numeric=C commandline_culture=en-US\n";
            DR_WriteDiagnostic(LocaleReady, sizeof(LocaleReady) - 1);
        }
        InitServerHooks();
    }
    else {
        Globals::EnableLogging = true;

        if (Globals::EnableLogging) {
            if (!IsRunningUnderWine()) {
                AllocConsole();
                // Players don't need the log window: keep it hidden, off the screen and the taskbar, so
                // it never covers the game and can't be closed by mistake (closing it ends the game).
                // DR_SHOW_CONSOLE=1 in the environment keeps it visible for troubleshooting.
                // The console host shows the window a moment after AllocConsole returns, and the game
                // shows it again whenever it changes screens (loading into the world, display mode
                // changes), so a small thread keeps it hidden for the whole session.
                char ShowConsole[2] = {};
                if (GetEnvironmentVariableA("DR_SHOW_CONSOLE", ShowConsole, sizeof(ShowConsole)) != 1 || ShowConsole[0] != '1') {
                    CreateThread(nullptr, 0, [](LPVOID) -> DWORD {
                        for (;;) {
                            HWND Console = GetConsoleWindow();
                            if (Console && IsWindowVisible(Console)) ShowWindow(Console, SW_HIDE);
                            Sleep(50);
                        }
                    }, nullptr, 0, nullptr);
                }
                FILE* Dummy;
                freopen_s(&Dummy, "CONOUT$", "w", stdout);
                freopen_s(&Dummy, "CONIN$", "r", stdin);
            }

            std::cout << "Welcome to Undaunted v" << UNDAUNTED_INTERNAL_VERSION << "!" << std::endl;
            std::cout << "prod. gwog :3" << std::endl;
            std::cout << "thanks to all who contributed in any way, you know who you are, dm me on discord if you want a named shoutout here :3" << std::endl;

            std::cout << "Running as a debug-enabled client!" << std::endl;
        }

        int NumArgs = 0;

        wchar_t** Args = CommandLineToArgvW(GetCommandLineW(), &NumArgs);

        if (NumArgs > 2) {
            Globals::MetagameAddress = Args[1];
        }

        DR_InitDiagnostics(); // only when GAMESERVER_READY_DIR is set, e.g. a manual debug launch
        InitClientHooks();
    }

    DWORD threadId;
    CreateThread(nullptr, 0x1000, (LPTHREAD_START_ROUTINE)MainThread, nullptr, 0, &threadId);
}

BOOL APIENTRY DllMain( HMODULE hModule,
                       DWORD  ul_reason_for_call,
                       LPVOID lpReserved
                     )
{
    switch (ul_reason_for_call)
    {
    case DLL_PROCESS_ATTACH:
        BootLog("DllMain PROCESS_ATTACH start");
        DisableThreadLibraryCalls(hModule);
        Init();
        BootLog("DllMain PROCESS_ATTACH end");
    case DLL_THREAD_ATTACH:
    case DLL_THREAD_DETACH:
    case DLL_PROCESS_DETACH:
        break;
    }
    return TRUE;
}













