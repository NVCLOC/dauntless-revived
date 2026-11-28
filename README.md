# Dauntless Revived — 1.4.3 Port (Build 237438)

A self-hosted / offline private-server port of **[Dauntless Revived](https://github.com/mixutin/dauntless-revived)** targeting the **Dauntless 1.4.3** client (Unreal Engine `4.24.3`, changelist `237438`).

Built on **[dauntless-revived](https://github.com/mixutin/dauntless-revived)** (fork of **[Undaunted](https://github.com/SyST3MDeV/Undaunted)** by gwog / Gregory Morford and contributors), licensed under **AGPL-3.0-only**.

> **Disclaimer:** This is an unofficial, non-commercial fan preservation project and is not affiliated with Phoenix Labs or Epic Games. **No copyrighted game files are distributed in this repository or its releases.** You must provide your own copy of the Dauntless `1.4.3` (build `237438`) Windows client.

---

## Feature Status (1.4.3 — Build 237438)

| Feature | Status | Notes |
|---|---|---|
| Local EOS / MCP Auth | Working | Local account key (`UUK_...`) auth against `127.0.0.1:61000`, no Epic account required |
| Ramsgate (Hub City) | Working | Dynamically spawned on UDP `8777` with full actor replication |
| XMPP Text Chat | Working | Local WebSocket XMPP server on `127.0.0.1:61099` (City & Party channels) |
| Tutorial Island | Working | Spawns `dia_moss_triforce` + tutorial Gnasher on demand via `UndauntedDeployServer` |
| Training Dojo | Working | Spawns on demand (`ShatteredIsles_TrainingDojo`) |
| Hunts & Behemoth Combat | Working | Dynamic headless island servers (UDP `8770–8775`), abilities, and movement adjustments |
| Inventory, Gear & Progression | Working | Persisted locally in SQLite (`UndauntedMetagame`) |
| Silent Background Servers | Working | All headless game servers spawn hidden by default (`DR_SHOW_CONSOLE=0`) |
| Windows GUI Launcher | Working | Lightweight `.NET 6` WinForms launcher (`Dauntless143Launcher`) with Job Object cleanup |

---

## Quick Start (GUI Launcher)

### Prerequisites
- Your own **Dauntless 1.4.3 (build `237438`)** Windows client (`Archon\Binaries\Win64\Dauntless-Win64-Shipping.exe`, SHA-256 `BDDDA722F3AD253DD11461DFDC8C80A2F512281C19C7DBFDA6DC9BBCE7471B8E`).
- [Node.js LTS](https://nodejs.org/) (v20+ recommended) for `UndauntedMetagame` and `UndauntedDeployServer`.
- [.NET 6 Desktop Runtime (x64)](https://dotnet.microsoft.com/en-us/download/dotnet/6.0) for `Dauntless143Launcher.exe`.
- A DLL loader proxy (`dxgi.dll`) placed in `Archon\Binaries\Win64\` alongside `UndauntedInternalServer.dll`.

### Steps
1. Build the Node backend services once (from the repository root):
   ```powershell
   cd UndauntedMetagame; npm ci; npm run build; cd ..
   cd UndauntedDeployServer; npm ci; npm run build; cd ..
   ```
2. Extract the release zip (`Dauntless143Launcher.exe` + `UndauntedInternalServer.dll`) into the repository root (or run `Dauntless143Launcher.exe` from its build folder).
3. Launch **`Dauntless143Launcher.exe`**:
   - Click **Browse...** and select your **Dauntless 1.4.3** folder (the directory containing `Archon\Binaries\Win64\Dauntless-Win64-Shipping.exe`). The path is saved in `launcher_config.json`.
   - The launcher automatically verifies and copies `UndauntedInternalServer.dll` into `Archon\Binaries\Win64\` if missing or outdated.
   - Click **Play**. On first run, the launcher automatically generates localhost-only `.env` configs (`127.0.0.1:61000` / `127.0.0.1:61001`), seeds a gameserver API key, registers a local player account, starts `UndauntedMetagame` and `UndauntedDeployServer` completely hidden in the background, waits for both ports, and launches the Dauntless 1.4.3 client.
4. Click **Logs ▾** anytime to view redirected output from the hidden background servers, or **Stop All** (or close the launcher) to cleanly terminate every backend process and spawned headless server via a Windows Job Object.

> **Diagnostics:** Set `DR_SHOW_CONSOLE=1` in the environment if you explicitly want to view spawned game server console windows. In Debug builds (`_DEBUG`), set `DR_BOOT_LOG=<path>` to write detailed hook/boot diagnostics.

---

## Build from Source

### Requirements
- Visual Studio 2022 (or Build Tools 2022) with **Desktop development with C++** (`x64` toolset)
- .NET 6 SDK (`x64`)
- Node.js LTS

### 1. Build `UndauntedInternalServer.dll` (Release | x64)
```powershell
& "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\MSBuild\Current\Bin\MSBuild.exe" `
  "UndauntedInternalServer\UndauntedInternalServer.vcxproj" `
  /t:Rebuild /p:Configuration=Release /p:Platform=x64 /m /nologo /v:minimal
```
Output: `UndauntedInternalServer\x64\Release\UndauntedInternalServer.dll`

### 2. Build `Dauntless143Launcher.exe` (Release | x64)
```powershell
dotnet build Dauntless143Launcher\Dauntless143Launcher.csproj -c Release
```
Output: `Dauntless143Launcher\bin\Release\net6.0-windows\Dauntless143Launcher.exe`

### 3. Build & Test Backend Services
```powershell
Push-Location UndauntedMetagame; npm ci; npm run build; Pop-Location
Push-Location UndauntedDeployServer; npm ci; npm run build; npm test; Pop-Location
```

---

## 1.4.3 Port Notes & Verified RVA Table

Target binary: `Dauntless-Win64-Shipping.exe` (build `237438`, `92,631,216` bytes, image base `0x140000000`).

### Key UE 4.24.3 Structural & SDK Changes from 1.4.4
- **Dumper-7 1.4.3 SDK regenerated:** `UClass::CastFlags` moved from `+0xD0` (1.4.4) to **`+0xB8`** (1.4.3), and `UFunction::FunctionFlags` moved from `+0xB0` (1.4.4) to **`+0x98`** (1.4.3). Always do a full `/t:Rebuild` after SDK updates.
- **`UNetDriver::ReplicationFrame`:** Moved from `+0x2AC` (1.4.4) to **`+0x410`** (1.4.3; `+0x2AC` in 1.4.3 is `bool bCollectNetStats`).
- **`UNetDriver::InitListen` vtable slot:** Moved from `+0x280` (1.4.4) to **`+0x268`** (1.4.3); `UWorld`'s `FNetworkNotify` subobject is at `(uint8_t*)World + 0x28`, and `UNetDriver::Notify` is at `+0x208`.
- **Non-owning `FString` safety:** Dumper-7's 1.4.3 `FString(const wchar_t*)` is non-owning; hooks writing into engine-owned `FString*` (`GetGameDefaultMap`, `FConfigCacheIni::GetString`) allocate via `FMemory::Realloc` (`0x1762C90`).
- **Dedicated server mode (`GIsClient`/`GIsServer`):** Located at `0x53A2049` (`GIsClient`) and `0x53A204A` (`GIsServer`); `FEngineLoop::PreInit` (`0x45C34E`/`0x45C35A`) and `FEngineLoop::Init` (`0x457D25`/`0x457D32`) are patched to preserve dedicated-server flags, and `UEngine::LoadMap`'s stripped `UWorld::Listen` call (`0x2E3132B`) is patched to return `true`.

### Verified 1.4.3 RVAs

| Symbol | 1.4.4 RVA | 1.4.3 RVA | Purpose |
|---|---:|---:|---|
| `GObjects` | — | `0x53C22B0` | SDK `TUObjectArray` |
| `GNames` | — | `0x53A8780` | SDK `FNamePool` |
| `GWorld` | — | `0x54DD610` | Global `UWorld*` |
| `FName::AppendString` | — | `0x182B560` | SDK `FName::ToString()` |
| `FName::FName(const wchar_t*, EFindName)` | — | `0x1825D60` | Native `FName` lookup/creation |
| `UObject::ProcessEvent` (vtable `0x42`) | — | `0x19EE800` | Server RPC guard & ability activation |
| `FMemory::Realloc` | — | `0x1762C90` | Engine-owned `FString` allocation |
| `FCommandLine::Get` | — | `0x17CB6B0` | Dedicated server command line hook |
| `FConfigCacheIni::GetString` | `0x1D09D50` | `0x17CEAE0` | Phoenix & MCP endpoint redirection |
| `UGameMapsSettings::GetGameDefaultMap` | `0x25A37C0` | `0x1F0D9C0` | Server map + hunt URL override |
| `UGameEngine::Tick` | — | `0x29E6510` | Authoritative server tick & replication loop |
| `UEngine::CreateNamedNetDriver` | — | `0x2E184A0` | `IpNetDriver` creation |
| `UEngine::FindNamedNetDriver` | — | `0x2E217E0` | `IpNetDriver` lookup |
| `UNetDriver::SetWorld` | — | `0x2B6C8B0` | Bind net driver to `UWorld` |
| `UNetDriver::SetReplicationDriver` | `0x3491720` | `0x2B6C770` | Disable ReplicationGraph on custom loop |
| `UIpNetDriver::TickDispatch` | `0x820120` | `0x4DD670` | Fix up `NetDriver->Notify` (`+0x208`) |
| `UWorld::InternalGetNetMode` | `0x378BDA0` | `0x2E8EC10` | Force `NM_DedicatedServer` (`1`) |
| `GetNetDriverInternal` | `0x3078AF0` | `0x27654A0` | Fallback to active `Networking::NetDriver` |
| `UNetConnection::IsNetReady` | `0x347E110` | `0x2B35390` | Always allow replication sends |
| `UNetConnection::ClientHasInitializedLevelFor` | `0x3458780` | `0x2B243A0` | Allow actor replication during level init |
| `UNetConnection::CreateChannelByName` | `0x3449E10` | `0x2B29A30` | Create actor channels |
| `UActorChannel::SetChannelActor` | `0x3283450` | `0x296D2B0` | Bind actor to channel & track assignments |
| `UActorChannel::ReplicateActor` | `0x327E860` | `0x29686F0` | Replicate actor properties & subobjects |
| `AActor::CallPreReplication` | `0x306B150` | `0x2757660` | Pre-replication gather |
| `APlayerController::SendClientAdjustment` | `0x359F9D0` | `0x2C7A2B0` | Authoritative movement correction |
| `FCurlHttpRequest::ProcessRequest` | `0x28A76C0` | `0x1FF9670` | Inject `x-undaunted-gameserver-apikey` |
| `FCurlHttpRequest::SetHeader` | `0x28AAAA0` | `0x1FFC7B0` | Set server HTTP auth/session headers |
| `UAbilitySystemComponent::InternalTryActivateAbility` | `0x10C8C80` | `0xC075E0` | Server-side ability activation |
| `PostLogin` | — | `0xE51230` | Install runtime server `ProcessEvent` hook |
| `GetPlayerStartForPlayer` | `0x1368660` | `0xE55380` | Spawn point selection & fall recovery |
| `HasFinishedLoading` | `0x1528000` | `0x102BF80` | Bypass client/server loading stall |
| `EACClientInit` | — | `0xA7F5C0` | Skip EAC client init (equivalent to `-NoEAC`) |
| `ServerBootCrash` | `0x2E4D7F0` | `0x2588EA0` | Prevent null deref in dedicated boot |
| `UEncounterableComponent::InitializeForPlayer` | `0x1658F90` | `0x1159770` | Prevent Ramsgate dedicated-server crash |

---

## Credits & License

- **Upstream:** [mixutin/dauntless-revived](https://github.com/mixutin/dauntless-revived)
- **Original Undaunted:** [SyST3MDeV/Undaunted](https://github.com/SyST3MDeV/Undaunted) by gwog (Gregory Morford) and contributors
- **License:** [AGPL-3.0-only](LICENSE.txt)
