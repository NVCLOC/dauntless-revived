# Dauntless 1.4.4 -> 1.4.3 (build 237438) RVA / Offset Audit

Source: `D:\dauntless-revived\UndauntedInternalServer` (Undaunted DLL, C++). Base address = module base of `Dauntless-Win64-Shipping.exe`.

All offsets are RVAs relative to the executable image base. `Globals::BaseAddress` is set at DLL load time from the host process module base.

## A. Active MinHook hooks (client + server)

| symbol_name | 1.4.4_rva | purpose | identifying_strings_or_heuristics |
|---|---|---|---|
| EACClientInitHook | 0xEF2440 | EAC client init (no-op under -NoEAC) | "Failed to create IGameClient instance!"; function checks `-NoEAC` |
| HasFinishedLoadingHook | 0x1528000 | Client finished loading gate | UGameEngine/HasFinishedLoading |
| ConfigCacheInitGetStringHook | 0x1D09D50 | Config cache string override | `GConfig`/`ConfigCacheIni` read of section/key |
| GetEscalationSeason | 0x14F2A30 | Escalation season registry | "Escalation" season name strings |
| ProcessEventClientHook | 0x1F61820 | Client ProcessEvent (press-start etc.) | UObject::ProcessEvent client path |
| GetGameDefaultMap | 0x25A37C0 | Server default map (Ramsgate) | "Ramsgate" map name |
| GetCommandLineHook | 0x1D06D40 | Command line rewrite (server args) | `-server`, `-log`, map path |
| ServerBootCrash | 0x2E4D7F0 | Avoid server boot crash | crash site in server boot |
| EncounterableSetupHook (server) | 0x1658f90 | Encounterable setup (combat text) | "Encounterable" |
| GameEngineTickHook | 0x3307100 | Game engine tick (player snapshot) | UGameEngine::Tick |
| FixupNetworkNotifyHook | 0x820120 | Network notify fixup | UNetDriver notify |
| ProcessRequest (server) | 0x28A76C0 | HTTP request processing | FHttpModule request |
| EncounterableSetupHook (combat text) | 0x1390300 | Combat text / encounterable | "Encounterable" (TODO rename) |
| PostLoginHook | 0x14B7460 | Post-login (player join) | AGameMode::PostLogin |
| IsNetReadyHook | 0x347E110 | Net ready gate | IsNetReady |
| SetReplicationDriverHook | 0x3491720 | Replication driver assignment | SetReplicationDriver |
| GetNetDriverInternalHook | 0x3078AF0 | Net driver internal | GetNetDriver |
| IsLevelInitForActorHook | 0x3458780 | Level init for actor | IsLevelInitializedForActor |
| GetStartSpotHook | 0x1368660 | Player start spot filter | GetPlayerStartForPlayer, GroupName |
| ProcessEventHook (server) | 0x1F61820 | Server ProcessEvent | UObject::ProcessEvent server path |
| NetModeHook | 0x378BDA0 | Force net mode (listen server) | NetMode / IsServer |
| GetEscalationSeason (server) | 0x14F2A30 | Escalation season (server) | "Escalation" |

## B. Commented-out / optional hooks

| symbol_name | 1.4.4_rva | purpose | identifying_strings_or_heuristics |
|---|---|---|---|
| GetTrackProgress | 0x1469E00 | Track progress (disabled) | track progress function |
| IsNetReadyHook (client) | 0x347E110 | Net ready (disabled client) | IsNetReady |
| GetActorCallspace | 0x3077710 | Actor callspace (disabled) | GetActorCallSpace |
| MakeDoDamageHook | 0x35996D0 | Damage hook (disabled) | MakeDamage / ApplyDamage |
| SprintHook | 0x137A800 | Stamina consume (disabled) | TryConsumeStamina |

## C. Direct calls (non-hook) into executable

| symbol_name | 1.4.4_rva | purpose | identifying_strings_or_heuristics |
|---|---|---|---|
| Ability activation (TryActivateAbility) | 0x10C8C80 | Gameplay ability activation | UAbilitySystemComponent::TryActivateAbility |
| SetHeader (HTTP) | 0x28AAAA0 | HTTP header setter | FHttpModule request headers |
| Net driver create | 0x371A5E0 | Create net driver | CreateNetDriver |
| Set world net driver | 0x3491890 | Assign world net driver | SetWorldNetDriver |
| Actor channel create | 0x3449E10 | Create actor channel | CreateChannel / UActorChannel |
| Actor channel init | 0x3283450 | Init actor channel | InitChannel |
| Actor channel ready | 0x327E860 | Is channel ready | IsChannelReady |
| Replicate actor | 0x306B150 | Replicate actor to driver | ReplicateActor |
| Player controller func | 0x359F9D0 | Player controller RPC | APlayerController |
| FMemory::Init | 0x1C8EE00 | Memory init (GIsServer path) | FMemory::Initialize |
| GetPlayerStartForPlayer | 0x1368660 | (also hook) | AArchonPlayerStart::GroupName |

## D. Binary patches (byte writes)

| symbol_name | 1.4.4_rva | purpose | identifying_strings_or_heuristics |
|---|---|---|---|
| Listen failure fixup | 0x372E746 | Force listen success (mov al,1) | function returning listen result |
| Ramsgate crash fixup | 0x1346A98 | Neutralize crash (xor esi,esi; xor eax,eax; nop) | Ramsgate load crash site |
| GIsServer patch | 0x7961AE | Set GIsServer=1 | global `GIsServer` (UE4 global) |
| GIsClient patch | 0x7961BB | Set GIsClient=0 | global `GIsClient` |
| GIsServer/GIsClient alt | 0x79A81B, 0x79A680, 0x79A815 | Secondary globals | GIsServer/GIsClient secondary refs |
| GIsServer byte | 0x5E4BC3A | GIsServer=1 (byte) | global byte |
| GIsClient byte | 0x5E4BC39 | GIsClient=0 (byte) | global byte |

## E. Feature module byte-pattern patches (offsets into code)

| symbol_name | 1.4.4_rva | purpose | identifying_strings_or_heuristics |
|---|---|---|---|
| GrannyPurchaseTabs::Install | 0x14B0F70 | Granny store purchase tabs | "GrannyPurchaseTabs"; store tab names |
| RamsStorePilot offsets | 0x16BCF70, 0x16BEAC0, 0x198D210, 0x198CB00 | Rams store pilot UI bytes | "RamsStorePilot"; Display/Icon/Top/Content bytes |
| StoreCategoryFix offsets | 0x198D210, 0x198CB00 | Store category fix | "StoreCategoryFix" |
| DualSenseIcons::Install / GetKeyInfoOffset | 0x1712EC0 | DualSense key info | "DualSense"; key info string |
| Networking::InitChannelTracking base | (uses BaseAddress) | Channel tracking | "Net driver create" log string |
| Networking globals | 0x306B150, 0x3449E10, 0x3283450, 0x327E860, 0x359F9D0, 0x3491890 | Actor channel replication | UActorChannel/ReplicateActor |
| DualSense::Install | (no offset, runtime) | DualSense support | "DualSense" |

## F. Networking / global function RVA (from Networking.cpp)

| symbol_name | 1.4.4_rva | purpose | identifying_strings_or_heuristics |
|---|---|---|---|
| CreateNetDriver | 0x371A5E0 | Create net driver | "Net driver create" log |
| SetWorldNetDriver | 0x3491890 | Set world net driver | World net driver |
| ReplicateActor | 0x306B150 | Replicate actor | ReplicateActor |
| CreateActorChannel | 0x3449E10 | Create actor channel | UActorChannel constructor |
| InitActorChannel | 0x3283450 | Init channel | InitChannel |
| IsChannelReady | 0x327E860 | Channel ready check | IsReady |
| PlayerControllerFunc | 0x359F9D0 | PC function | APlayerController |

## G. Struct/field offsets (accessed by hooks, UE4 layout)

Cross-check in Phase 3. Notably:
- `UObject::Index` (ScreenIndex) — standard UE4.
- `UObject::Class`, `UFunction` lookups by name strings ("PressStartScreen_bps_C.Construct", "Internal_OnDismissRequested").
- `GObjects` global (standard UE4 `GUObjectArray`).

## H. Executable hash / version enforcement

- Deploy scripts pin `ExeSha256 = D3D41E614908D2BEFD518B27046D9822D6130EF12BA3504BABBDB786BEF9CFF4` for 1.4.4 (build 239827).
- `TARGET_CHANGELIST=239827` in metagame `.env`.
- For 1.4.3: exe SHA-256 = `BDDDA722F3AD253DD11461DFDC8C80A2F512281C19C7DBFDA6DC9BBCE7471B8E`, size 92,631,216 bytes, build 237438.
- DLL does not hash-check exe; only deploy scripts and metagame changelist.

## I. Hardcoded byte patterns to re-locate in 1.4.3

- GIsServer/GIsClient byte patches (0x7961AE etc.) depend on codegen of `GEngine`/global init; locate by xref to globals `GIsServer`/`GIsClient` or strings.
- Ramsgate crash fixup (0x1346A98): locate by crash stack / function containing the patched bytes.
- Listen failure fixup (0x372E746): locate by `Listen` result function.
- RamsStorePilot/StoreCategoryFix: locate by store UI bytes or strings ("RamsStore", "StoreCategory").
- GrannyPurchaseTabs: locate by store tab strings.
- DualSenseIcons: locate by "DualSense" / key info string.
