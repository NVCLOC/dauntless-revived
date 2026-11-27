# 1.4.4 -> 1.4.3 Ghidra Mapping (build 237438)

PE image base used by Ghidra: `0x140000000`. Absolute address minus image base = RVA.
`Globals::BaseAddress + <rva>` in the DLL therefore maps to absolute `0x140000000 + <1.4.3 rva>`.

Program imported/analyzed at `ari@100.77.95.72:/home/ari/ghidra-projects/dauntless143/Dauntless143.gpr`
from `D:\Dauntless_1.4.3\Archon\Binaries\Win64\Dauntless-Win64-Shipping.exe`.
SHA-256 `BDDDA722F3AD253DD11461DFDC8C80A2F512281C19C7DBFDA6DC9BBCE7471B8E`, size 92,631,216.

## High confidence (string xref + signature / decompile match)

| symbol_name | 1.4.4 RVA | 1.4.3 absolute | 1.4.3 RVA | confidence | evidence |
|---|---|---|---|---|---|
| EACClientInitHook | 0xEF2440 | 0x140A7F5C0 | 0xA7F5C0 | high | xref to "Failed to create IGameClient instance!"; decompile contains `FEasyAntiCheatClient::LoadEACLibrary`, `easyanticheat_x64.dll`, `CreateGameClient` |
| HasFinishedLoadingHook | 0x1528000 | 0x14102BF80 | 0x102BF80 | high | xref to `L"HasFinishedLoading"`; `bool` returning function, matches hook signature |
| GetEscalationSeason (UHuntCatalog::IsHuntUnlocked) | 0x14F2A30 | 0x140FF1000 | 0xFF1000 | high | xref to "UHuntCatalog::IsHuntUnlocked - invalid player controller or quest system"; 5 params match hook |
| PostLoginHook | 0x14B7460 | 0x140E51230 | 0xE51230 | high | xref to "AArchonGameMode::PostLogin with PlayerState %s" |
| GetStartSpotHook (GetPlayerStartForPlayer) | 0x1368660 | 0x140E55380 | 0xE55380 | medium | xref to "GetPlayerStartForPlayer: Player start detected - group [%s], index [%d]"; second candidate FUN_140E78AD0 from "Defaulting to first player start" — ambiguous |

## Medium / ambiguous candidates

| symbol_name | 1.4.4 RVA | candidate 1.4.3 absolute | confidence | note |
|---|---|---|---|---|
| GetGameDefaultMap | 0x25A37C0 | 0x141F0D860 / 0x141F0E300 | low | functions build/select map path; neither is an exact `FString GetGameDefaultMap()` match |
| Listen failure byte patch | 0x372E746 | FUN_1404C44E0 / FUN_1404C0190 | low | string xrefs "Failed to init net driver ListenURL" and "NetworkFailure %s: %s"; exact 5-byte site not verified |
| EncounterableSetupHook | 0x1658F90 | 0x14159770 / 0x14115CB20 | low | "UEncounterableComponent::..." string xrefs; multiple candidates |
| Combat text (EncounterableSetupHook) | 0x1390300 | not located | none | — |
| ProcessRequest | 0x28A76C0 | not located | none | "ProcessRequest failed" strings are unrelated online-subsystem code |
| GameEngineTickHook | 0x3307100 | not located | none | — |
| FixupNetworkNotifyHook | 0x820120 | not located | none | — |
| IsNetReadyHook | 0x347E110 | not located | none | 0x143BA4580 is a cvar description, not the function |
| SetReplicationDriverHook | 0x3491720 | not located | none | — |
| GetNetDriverInternalHook | 0x3078AF0 | not located | none | — |
| IsLevelInitForActorHook | 0x3458780 | not located | none | — |
| NetModeHook | 0x378BDA0 | not located | none | — |
| ConfigCacheInitGetStringHook | 0x1D09D50 | not located | none | — |
| ProcessEventClientHook / ProcessEventHook | 0x1F61820 | not located | none | — |
| GIsServer / GIsClient byte globals | 0x7961AE, 0x7961BB, 0x79A81B, 0x79A680, 0x79A815, 0x5E4BC39/3A | not located | none | — |
| Ramsgate crash byte patch | 0x1346A98 | not located | none | — |
| GrannyPurchaseTabs | 0x14B0F70 | not located | none | "Granny" strings absent from 1.4.3 |
| RamsStorePilot / StoreCategoryFix | 0x16BCF70, 0x16BEAC0, 0x198D210, 0x198CB00 | not located | none | "RamsStore" strings absent from 1.4.3 |
| DualSenseIcons | 0x1712EC0 | not located | none | "DualSense" strings absent from 1.4.3 |
| Networking direct calls (0x306B150, 0x3449E10, 0x3283450, 0x327E860, 0x359F9D0, 0x3491890, 0x371A5E0, 0x10C8C80, 0x28AAAA0) | — | not located | none | — |

## Blocker

Only 4-5 of the ~43 required offsets could be located with high/medium confidence. A correct DLL port requires
resolving every active hook and byte patch; guessing the rest would crash the game. A 1.4.4 reference executable
is not available locally and is not published in the manifest archive, so a binary diff / fuzzy function match
cannot be used to complete the mapping. Phase 4 (build DLLs) and Phase 5 (smoke test + shortcut) are therefore
blocked pending the 1.4.4 binary or a decision to accept a partial/unverified port.
