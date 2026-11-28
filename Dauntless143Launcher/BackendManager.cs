using System.Diagnostics;
using System.Net.Http.Json;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Text;
using System.Text.Json;

namespace Dauntless143Launcher;

internal enum ServiceState
{
    Stopped,
    Starting,
    Running,
    Error
}

internal sealed class BackendManager : IDisposable
{
    private const int MetagamePort = 61000;
    private const int DeployPort = 61001;

    private JobObject? _job;
    private Process? _metagame;
    private Process? _deploy;
    private Process? _client;
    private readonly HttpClient _http = new() { Timeout = TimeSpan.FromSeconds(10) };

    public event Action<string, string>? LogReceived;
    public event Action<ServiceState, ServiceState, ServiceState>? StateChanged;

    public ServiceState MetagameState { get; private set; } = ServiceState.Stopped;
    public ServiceState DeployState { get; private set; } = ServiceState.Stopped;
    public ServiceState ClientState { get; private set; } = ServiceState.Stopped;

    private void EmitLog(string source, string message)
    {
        if (string.IsNullOrWhiteSpace(message)) return;
        LogReceived?.Invoke(source, message.TrimEnd());
    }

    private void UpdateStates(ServiceState? meta = null, ServiceState? deploy = null, ServiceState? client = null)
    {
        if (meta.HasValue) MetagameState = meta.Value;
        if (deploy.HasValue) DeployState = deploy.Value;
        if (client.HasValue) ClientState = client.Value;
        StateChanged?.Invoke(MetagameState, DeployState, ClientState);
    }

    public static string? FindNodeExecutable()
    {
        var candidates = new[]
        {
            Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFiles), "nodejs", "node.exe"),
            Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ProgramFilesX86), "nodejs", "node.exe")
        };
        foreach (var path in candidates)
        {
            if (File.Exists(path)) return path;
        }

        var pathEnv = Environment.GetEnvironmentVariable("PATH") ?? string.Empty;
        foreach (var dir in pathEnv.Split(Path.PathSeparator, StringSplitOptions.RemoveEmptyEntries))
        {
            var full = Path.Combine(dir.Trim(), "node.exe");
            if (File.Exists(full)) return full;
        }

        return null;
    }

    public static string? FindSourceDll(string serverRoot)
    {
        var candidates = new[]
        {
            Path.Combine(AppContext.BaseDirectory, "UndauntedInternalServer.dll"),
            Path.Combine(serverRoot, "UndauntedInternalServer", "x64", "Release", "UndauntedInternalServer.dll"),
            Path.Combine(serverRoot, "UndauntedInternalServer.dll")
        };
        return candidates.FirstOrDefault(File.Exists);
    }

    public string SyncInternalServerDll(LauncherConfig config)
    {
        if (!LauncherConfig.IsValidGameDirectory(config.GameDirectory))
            return "Select a valid Dauntless 1.4.3 folder first.";

        var win64Dir = LauncherConfig.GetGameBinariesDir(config.GameDirectory);
        var destDll = Path.Combine(win64Dir, "UndauntedInternalServer.dll");
        var sourceDll = FindSourceDll(config.ServerRootDirectory);

        if (sourceDll == null)
        {
            return File.Exists(destDll)
                ? "Using existing UndauntedInternalServer.dll in game folder."
                : "UndauntedInternalServer.dll not found next to launcher or in build output.";
        }

        if (File.Exists(destDll) && FilesHaveSameHash(sourceDll, destDll))
        {
            SyncOptionalProxyDll(config.ServerRootDirectory, win64Dir);
            return "UndauntedInternalServer.dll is up to date.";
        }

        File.Copy(sourceDll, destDll, overwrite: true);
        SyncOptionalProxyDll(config.ServerRootDirectory, win64Dir);
        EmitLog("Launcher", $"Copied UndauntedInternalServer.dll -> {destDll}");
        return "Updated UndauntedInternalServer.dll in Archon\\Binaries\\Win64.";
    }

    private void SyncOptionalProxyDll(string serverRoot, string win64Dir)
    {
        var destProxy = Path.Combine(win64Dir, "dxgi.dll");
        if (File.Exists(destProxy)) return;

        var candidates = new[]
        {
            Path.Combine(AppContext.BaseDirectory, "dxgi.dll"),
            Path.Combine(serverRoot, "dxgi.dll")
        };
        var src = candidates.FirstOrDefault(File.Exists);
        if (src != null)
        {
            File.Copy(src, destProxy, overwrite: false);
            EmitLog("Launcher", $"Copied DLL proxy dxgi.dll -> {destProxy}");
        }
    }

    private static bool FilesHaveSameHash(string pathA, string pathB)
    {
        var fiA = new FileInfo(pathA);
        var fiB = new FileInfo(pathB);
        if (fiA.Length != fiB.Length) return false;
        using var sha = SHA256.Create();
        using var sA = File.OpenRead(pathA);
        using var sB = File.OpenRead(pathB);
        var hashA = sha.ComputeHash(sA);
        var hashB = sha.ComputeHash(sB);
        return hashA.AsSpan().SequenceEqual(hashB);
    }

    public async Task StartAndPlayAsync(LauncherConfig config, CancellationToken ct)
    {
        if (!LauncherConfig.IsValidGameDirectory(config.GameDirectory))
            throw new InvalidOperationException("Please select a valid Dauntless 1.4.3 installation folder.");

        var nodePath = FindNodeExecutable()
            ?? throw new InvalidOperationException("Node.js (node.exe) was not found. Please install Node.js LTS.");

        var metaDir = Path.Combine(config.ServerRootDirectory, "UndauntedMetagame");
        var deployDir = Path.Combine(config.ServerRootDirectory, "UndauntedDeployServer");
        var metaEntry = Path.Combine(metaDir, "dist", "server.js");
        var deployEntry = Path.Combine(deployDir, "dist", "server.js");

        if (!File.Exists(metaEntry) || !File.Exists(deployEntry))
            throw new InvalidOperationException(
                $"Built backend servers not found under '{config.ServerRootDirectory}'. Run 'npm run build' in UndauntedMetagame and UndauntedDeployServer first.");

        EmitLog("Launcher", SyncInternalServerDll(config));
        EnsureLocalEngineIni();

        _job ??= new JobObject();
        var gameExe = LauncherConfig.GetGameExePath(config.GameDirectory).Replace('\\', '/');
        var (dataDir, dbPath, deployApiKey) = EnsureBackendEnvFiles(config, metaDir, deployDir, gameExe);
        RepairInterruptedInitialDbIfNeeded(nodePath, metaDir, dbPath);

        // Start UndauntedMetagame hidden and wait until migrations + HTTP listener are ready
        if (!await IsLocalPortOpenAsync(MetagamePort))
        {
            UpdateStates(meta: ServiceState.Starting);
            EmitLog("Launcher", "Starting UndauntedMetagame (127.0.0.1:61000)...");
            _metagame = StartHiddenNodeProcess(nodePath, metaDir, "Metagame", new Dictionary<string, string>());
            _job.TryAddProcess(_metagame);
            _metagame.Exited += (_, _) =>
            {
                EmitLog("Metagame", $"Process exited (code {_metagame?.ExitCode}).");
                UpdateStates(meta: ServiceState.Stopped);
            };
        }
        else
        {
            EmitLog("Launcher", "UndauntedMetagame already listening on 127.0.0.1:61000.");
            UpdateStates(meta: ServiceState.Running);
        }

        if (!await WaitForPortAsync(MetagamePort, _metagame, TimeSpan.FromSeconds(45), ct))
        {
            UpdateStates(meta: ServiceState.Error);
            if (_metagame is { HasExited: true })
                throw new InvalidOperationException($"UndauntedMetagame exited unexpectedly (code {_metagame.ExitCode}). Check the Logs panel for details.");
            throw new TimeoutException("Timed out waiting for UndauntedMetagame on 127.0.0.1:61000.");
        }
        UpdateStates(meta: ServiceState.Running);

        // Ensure DeployServer's METAGAME_API_KEY is registered after Drizzle migrations have run
        if (!string.IsNullOrWhiteSpace(deployApiKey))
        {
            EnsureGameserverApiKeyRegistered(nodePath, metaDir, dbPath, deployApiKey);
        }

        // Start UndauntedDeployServer hidden with DR_SHOW_CONSOLE=0 and user's chosen game binary
        if (!await IsLocalPortOpenAsync(DeployPort))
        {
            UpdateStates(deploy: ServiceState.Starting);
            EmitLog("Launcher", "Starting UndauntedDeployServer (127.0.0.1:61001)...");
            _deploy = StartHiddenNodeProcess(nodePath, deployDir, "Deploy", new Dictionary<string, string>
            {
                ["DR_SHOW_CONSOLE"] = "0",
                ["GAMESERVER_BINARY_PATH"] = gameExe
            });
            _job.TryAddProcess(_deploy);
            _deploy.Exited += (_, _) =>
            {
                EmitLog("Deploy", $"Process exited (code {_deploy?.ExitCode}).");
                UpdateStates(deploy: ServiceState.Stopped);
            };
        }
        else
        {
            EmitLog("Launcher", "UndauntedDeployServer already listening on 127.0.0.1:61001.");
            UpdateStates(deploy: ServiceState.Running);
        }

        if (!await WaitForPortAsync(DeployPort, _deploy, TimeSpan.FromSeconds(45), ct))
        {
            UpdateStates(deploy: ServiceState.Error);
            if (_deploy is { HasExited: true })
                throw new InvalidOperationException($"UndauntedDeployServer exited unexpectedly (code {_deploy.ExitCode}). Check the Logs panel for details.");
            throw new TimeoutException("Timed out waiting for UndauntedDeployServer on 127.0.0.1:61001.");
        }
        UpdateStates(deploy: ServiceState.Running);

        var accountKey = await EnsureAccountKeyAsync(config, metaDir, dataDir, ct);
        LaunchGameClient(config, accountKey);
    }

    private (string DataDir, string DbPath, string? DeployApiKey) EnsureBackendEnvFiles(
        LauncherConfig config,
        string metaDir,
        string deployDir,
        string gameExeForwardSlash)
    {
        var dataDir = Path.Combine(config.ServerRootDirectory, "data");
        Directory.CreateDirectory(dataDir);

        var metaEnvPath = Path.Combine(metaDir, ".env");
        var deployEnvPath = Path.Combine(deployDir, ".env");
        var defaultDbPath = Path.Combine(dataDir, "undaunted.db");

        if (!File.Exists(metaEnvPath))
        {
            using var rsa = RSA.Create(2048);
            var privPem = new string(PemEncoding.Write("PRIVATE KEY", rsa.ExportPkcs8PrivateKey())) + "\n";
            var pubPem = new string(PemEncoding.Write("PUBLIC KEY", rsa.ExportSubjectPublicKeyInfo())) + "\n";
            var privB64 = Convert.ToBase64String(Encoding.UTF8.GetBytes(privPem));
            var pubB64 = Convert.ToBase64String(Encoding.UTF8.GetBytes(pubPem));

            var metaEnv = string.Join(Environment.NewLine, new[]
            {
                "PORT=61000",
                "BIND_HOST=127.0.0.1",
                "AUTH_MODE=APIKEY",
                $"DB_FILENAME={defaultDbPath.Replace('\\', '/')}",
                "TARGET_CHANGELIST=237438",
                "QOS_TARGET_URL=http://127.0.0.1:61000/QoS",
                "MATCHMAKING_MODE=DEPLOYSERVER",
                "DEPLOYSERVER_URL=127.0.0.1:61001",
                "REGISTRATION_MODE=OPEN",
                "NODE_ENV=production",
                $"AUTH_SIGNING_PRIVKEY_B64={privB64}",
                $"AUTH_SIGNING_PUBKEY_B64={pubB64}"
            }) + Environment.NewLine;

            File.WriteAllText(metaEnvPath, metaEnv, Encoding.ASCII);
            EmitLog("Launcher", "Generated initial localhost UndauntedMetagame\\.env.");
        }

        if (!File.Exists(deployEnvPath))
        {
            var generatedGsKey = Convert.ToHexString(RandomNumberGenerator.GetBytes(24)).ToLowerInvariant();
            var deployEnv = string.Join(Environment.NewLine, new[]
            {
                "PORT=61001",
                "BIND_HOST=127.0.0.1",
                "MY_IP=127.0.0.1",
                "PORT_RANGE_BEGIN=8770",
                "PORT_RANGE_END=8777",
                $"GAMESERVER_BINARY_PATH={gameExeForwardSlash}",
                $"METAGAME_API_KEY={generatedGsKey}",
                "SECONDS_TO_WAIT_BETWEEN_GAMESERVER_STARTUP=5",
                "DR_SHOW_CONSOLE=0",
                "NODE_ENV=production"
            }) + Environment.NewLine;

            File.WriteAllText(deployEnvPath, deployEnv, Encoding.ASCII);
            EmitLog("Launcher", "Generated initial localhost UndauntedDeployServer\\.env.");
        }

        var configuredDb = ReadEnvValue(metaEnvPath, "DB_FILENAME");
        var resolvedDbPath = string.IsNullOrWhiteSpace(configuredDb)
            ? defaultDbPath
            : Path.IsPathRooted(configuredDb)
                ? configuredDb
                : Path.GetFullPath(Path.Combine(metaDir, configuredDb));

        var dbParent = Path.GetDirectoryName(resolvedDbPath);
        if (!string.IsNullOrWhiteSpace(dbParent))
            Directory.CreateDirectory(dbParent);

        var deployApiKey = ReadEnvValue(deployEnvPath, "METAGAME_API_KEY");
        return (dataDir, resolvedDbPath, deployApiKey);
    }

    private static string? ReadEnvValue(string envPath, string key)
    {
        if (!File.Exists(envPath)) return null;
        var prefix = key + "=";
        foreach (var rawLine in File.ReadAllLines(envPath))
        {
            var line = rawLine.Trim();
            if (line.StartsWith('#') || !line.StartsWith(prefix, StringComparison.OrdinalIgnoreCase))
                continue;
            return line[prefix.Length..].Trim().Trim('"');
        }
        return null;
    }

    private void RepairInterruptedInitialDbIfNeeded(string nodePath, string metaDir, string dbPath)
    {
        if (!File.Exists(dbPath)) return;
        try
        {
            var script =
                "const DB=require('./node_modules/better-sqlite3');" +
                "const db=new DB(process.argv[1]);" +
                "const has=(n)=>!!db.prepare(\"SELECT 1 FROM sqlite_master WHERE type='table' AND name=?\").get(n);" +
                "if(!has('__drizzle_migrations') && !has('players') && has('gameserverapikeystoregister')){" +
                "  db.exec('DROP TABLE gameserverapikeystoregister');" +
                "  console.log('repaired');" +
                "}" +
                "db.close();";
            var output = RunHiddenNodeSnippet(nodePath, metaDir, script, dbPath);
            if (output.Contains("repaired", StringComparison.Ordinal))
                EmitLog("Launcher", "Cleaned up uninitialized pre-migration table in undaunted.db.");
        }
        catch
        {
        }
    }

    private void EnsureGameserverApiKeyRegistered(string nodePath, string metaDir, string dbPath, string gsKey)
    {
        try
        {
            var keyHash = Convert.ToHexString(SHA256.HashData(Encoding.UTF8.GetBytes(gsKey))).ToLowerInvariant();
            var script =
                "const DB=require('./node_modules/better-sqlite3');" +
                "const db=new DB(process.argv[1]);" +
                "const row=db.prepare('SELECT id FROM gameserverapikeys WHERE keyHash = ?').get(process.argv[2]);" +
                "if(!row){ db.prepare('INSERT INTO gameserverapikeys (keyHash) VALUES (?)').run(process.argv[2]); console.log('inserted'); }" +
                "db.close();";
            var output = RunHiddenNodeSnippet(nodePath, metaDir, script, dbPath, keyHash);
            if (output.Contains("inserted", StringComparison.Ordinal))
                EmitLog("Launcher", "Registered DeployServer gameserver API key in metagame database.");
        }
        catch (Exception ex)
        {
            EmitLog("Launcher", $"Warning: could not register gameserver API key: {ex.Message}");
        }
    }

    private static string RunHiddenNodeSnippet(string nodePath, string workingDir, string script, params string[] args)
    {
        var psi = new ProcessStartInfo
        {
            FileName = nodePath,
            WorkingDirectory = workingDir,
            UseShellExecute = false,
            CreateNoWindow = true,
            WindowStyle = ProcessWindowStyle.Hidden,
            RedirectStandardOutput = true,
            RedirectStandardError = true
        };
        psi.ArgumentList.Add("-e");
        psi.ArgumentList.Add(script);
        foreach (var a in args) psi.ArgumentList.Add(a);

        using var p = Process.Start(psi) ?? throw new InvalidOperationException("Failed to start node helper.");
        var stdout = p.StandardOutput.ReadToEnd();
        var stderr = p.StandardError.ReadToEnd();
        p.WaitForExit(10000);
        if (p.ExitCode != 0)
            throw new InvalidOperationException(string.IsNullOrWhiteSpace(stderr) ? $"node exited with code {p.ExitCode}" : stderr.Trim());
        return stdout;
    }

    private async Task<string> EnsureAccountKeyAsync(LauncherConfig config, string metaDir, string dataDir, CancellationToken ct)
    {
        var keyCandidates = new List<string>();
        if (!string.IsNullOrWhiteSpace(config.AccountKeyFile))
            keyCandidates.Add(config.AccountKeyFile);

        // If UndauntedMetagame\.env already points DB_FILENAME at an existing data directory, check owner.key there too.
        var metaEnvPath = Path.Combine(metaDir, ".env");
        if (File.Exists(metaEnvPath))
        {
            foreach (var rawLine in File.ReadAllLines(metaEnvPath))
            {
                var line = rawLine.Trim();
                if (line.StartsWith("DB_FILENAME=", StringComparison.OrdinalIgnoreCase))
                {
                    var dbFile = line["DB_FILENAME=".Length..].Trim().Trim('"');
                    var dbDir = Path.GetDirectoryName(dbFile);
                    if (!string.IsNullOrWhiteSpace(dbDir))
                        keyCandidates.Add(Path.Combine(dbDir, "owner.key"));
                }
            }
        }

        keyCandidates.Add(Path.Combine(dataDir, "owner.key"));
        keyCandidates.Add(Path.Combine(AppContext.BaseDirectory, "owner.key"));

        foreach (var path in keyCandidates)
        {
            if (File.Exists(path))
            {
                var existing = File.ReadAllText(path).Trim();
                if (!string.IsNullOrWhiteSpace(existing))
                    return existing;
            }
        }

        // First-time user: register a local account against 127.0.0.1:61000 (REGISTRATION_MODE=OPEN)
        var username = string.IsNullOrWhiteSpace(config.Username) ? "Slayer" : config.Username.Trim();
        EmitLog("Launcher", $"No local account key found; registering local account '{username}'...");
        var payload = JsonSerializer.Serialize(new { Username = username });
        using var reqContent = new StringContent(payload, Encoding.UTF8, "application/json");
        using var resp = await _http.PostAsync(
            $"http://127.0.0.1:{MetagamePort}/undaunted/api/Register",
            reqContent,
            ct);

        if (!resp.IsSuccessStatusCode)
        {
            var body = await resp.Content.ReadAsStringAsync(ct);
            throw new InvalidOperationException($"Account registration failed ({(int)resp.StatusCode}): {body}");
        }

        using var doc = JsonDocument.Parse(await resp.Content.ReadAsStringAsync(ct));
        var uuk = doc.RootElement.GetProperty("UUK").GetString();
        if (string.IsNullOrWhiteSpace(uuk))
            throw new InvalidOperationException("Metagame did not return a user account key (UUK).");

        var targetKeyPath = string.IsNullOrWhiteSpace(config.AccountKeyFile)
            ? Path.Combine(dataDir, "owner.key")
            : config.AccountKeyFile;
        Directory.CreateDirectory(Path.GetDirectoryName(targetKeyPath)!);
        File.WriteAllText(targetKeyPath, uuk + Environment.NewLine, Encoding.ASCII);
        config.AccountKeyFile = targetKeyPath;
        config.Save();
        EmitLog("Launcher", $"Registered local account key -> {targetKeyPath}");
        return uuk;
    }

    private void EnsureLocalEngineIni()
    {
        try
        {
            var cfgDir = Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                "Archon", "Saved", "Config", "WindowsClient");
            Directory.CreateDirectory(cfgDir);
            var engineIni = Path.Combine(cfgDir, "Engine.ini");
            var existing = File.Exists(engineIni) ? File.ReadAllLines(engineIni).ToList() : new List<string>();

            var filtered = new List<string>();
            bool skippingXmpp = false;
            foreach (var line in existing)
            {
                if (line.Trim().Equals("[OnlineSubsystemMcp.XMPP]", StringComparison.OrdinalIgnoreCase))
                {
                    skippingXmpp = true;
                    continue;
                }
                if (skippingXmpp && line.TrimStart().StartsWith('['))
                    skippingXmpp = false;
                if (!skippingXmpp)
                    filtered.Add(line);
            }

            if (filtered.Count > 0 && !string.IsNullOrWhiteSpace(filtered[^1]))
                filtered.Add(string.Empty);

            filtered.Add("[OnlineSubsystemMcp.XMPP]");
            filtered.Add("ServerAddr=\"ws://127.0.0.1\"");
            filtered.Add("ServerPort=61099");
            filtered.Add("bUseSSL=false");

            File.WriteAllLines(engineIni, filtered, Encoding.ASCII);
        }
        catch (Exception ex)
        {
            EmitLog("Launcher", $"Warning: could not update Engine.ini XMPP block: {ex.Message}");
        }
    }

    private Process StartHiddenNodeProcess(string nodePath, string workingDir, string logSource, Dictionary<string, string> envOverrides)
    {
        var psi = new ProcessStartInfo
        {
            FileName = nodePath,
            WorkingDirectory = workingDir,
            UseShellExecute = false,
            CreateNoWindow = true,
            WindowStyle = ProcessWindowStyle.Hidden,
            RedirectStandardOutput = true,
            RedirectStandardError = true
        };
        psi.ArgumentList.Add("--env-file=.env");
        psi.ArgumentList.Add("dist/server.js");

        foreach (var kv in envOverrides)
            psi.Environment[kv.Key] = kv.Value;

        var proc = new Process { StartInfo = psi, EnableRaisingEvents = true };
        proc.OutputDataReceived += (_, e) => { if (e.Data != null) EmitLog(logSource, e.Data); };
        proc.ErrorDataReceived += (_, e) => { if (e.Data != null) EmitLog(logSource, "[ERR] " + e.Data); };
        if (!proc.Start())
            throw new InvalidOperationException($"Failed to start {logSource}.");

        proc.BeginOutputReadLine();
        proc.BeginErrorReadLine();
        return proc;
    }

    private void LaunchGameClient(LauncherConfig config, string accountKey)
    {
        if (_client != null && !_client.HasExited)
        {
            EmitLog("Launcher", "Game client is already running.");
            return;
        }

        var win64Dir = LauncherConfig.GetGameBinariesDir(config.GameDirectory);
        var gameExe = LauncherConfig.GetGameExePath(config.GameDirectory);

        var psi = new ProcessStartInfo
        {
            FileName = gameExe,
            WorkingDirectory = win64Dir,
            UseShellExecute = false
        };

        var args = new List<string>
        {
            $"127.0.0.1:{MetagamePort}",
            $"-AUTH_PASSWORD={accountKey}",
            "-AUTH_LOGIN=unused",
            "-AUTH_TYPE=exchangecode",
            "-epicapp=appidlol",
            "-epicenv=Prod",
            "-EpicPortal",
            "-epicusername=usernamelol",
            "-epicuserid=useridlol",
            "-epiclocale=en-US",
            "-epicsandboxid=sandboxidlol",
            "-epicdeploymentid=deploymentidlol",
            "-NoEAC"
        };

        if (config.WindowedMode)
        {
            args.Add("-windowed");
            args.Add("-ResX=1280");
            args.Add("-ResY=720");
        }

        foreach (var a in args) psi.ArgumentList.Add(a);
        psi.Environment["DR_SHOW_CONSOLE"] = "0";

        var client = new Process { StartInfo = psi, EnableRaisingEvents = true };
        client.Exited += (_, _) =>
        {
            EmitLog("Client", $"Game client exited (code {client.ExitCode}).");
            UpdateStates(client: ServiceState.Stopped);
        };

        UpdateStates(client: ServiceState.Starting);
        if (!client.Start())
        {
            UpdateStates(client: ServiceState.Error);
            throw new InvalidOperationException("Failed to launch Dauntless-Win64-Shipping.exe.");
        }

        _client = client;
        EmitLog("Launcher", $"Launched Dauntless 1.4.3 client (PID {client.Id}).");
        UpdateStates(client: ServiceState.Running);
    }

    public void StopAll()
    {
        EmitLog("Launcher", "Stopping all services and spawned game servers...");

        try
        {
            if (_client != null && !_client.HasExited)
                _client.Kill(entireProcessTree: true);
        }
        catch { }

        try
        {
            if (_deploy != null && !_deploy.HasExited)
                _deploy.Kill(entireProcessTree: true);
        }
        catch { }

        try
        {
            if (_metagame != null && !_metagame.HasExited)
                _metagame.Kill(entireProcessTree: true);
        }
        catch { }

        try
        {
            _job?.TerminateAll(0);
            _job?.Dispose();
            _job = null;
        }
        catch { }

        _client = null;
        _deploy = null;
        _metagame = null;
        UpdateStates(ServiceState.Stopped, ServiceState.Stopped, ServiceState.Stopped);
        EmitLog("Launcher", "All services stopped.");
    }

    private static async Task<bool> IsLocalPortOpenAsync(int port)
    {
        using var tcp = new TcpClient();
        try
        {
            using var cts = new CancellationTokenSource(400);
            await tcp.ConnectAsync("127.0.0.1", port, cts.Token);
            return true;
        }
        catch
        {
            return false;
        }
    }

    private static async Task<bool> WaitForPortAsync(int port, Process? ownerProcess, TimeSpan timeout, CancellationToken ct)
    {
        var deadline = DateTime.UtcNow + timeout;
        while (DateTime.UtcNow < deadline && !ct.IsCancellationRequested)
        {
            if (await IsLocalPortOpenAsync(port))
                return true;
            if (ownerProcess is { HasExited: true })
                return false;
            await Task.Delay(250, ct);
        }
        return false;
    }

    public void Dispose()
    {
        StopAll();
        _http.Dispose();
    }
}
