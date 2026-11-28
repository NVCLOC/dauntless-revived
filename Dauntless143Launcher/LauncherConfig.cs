using System.Text.Json;

namespace Dauntless143Launcher;

internal sealed class LauncherConfig
{
    public string GameDirectory { get; set; } = string.Empty;
    public string ServerRootDirectory { get; set; } = string.Empty;
    public string AccountKeyFile { get; set; } = string.Empty;
    public string Username { get; set; } = "Slayer";
    public bool WindowedMode { get; set; } = false;

    private static readonly JsonSerializerOptions JsonOptions = new()
    {
        WriteIndented = true
    };

    public static string ConfigPath =>
        Path.Combine(AppContext.BaseDirectory, "launcher_config.json");

    public static LauncherConfig Load()
    {
        try
        {
            if (File.Exists(ConfigPath))
            {
                var json = File.ReadAllText(ConfigPath);
                var cfg = JsonSerializer.Deserialize<LauncherConfig>(json);
                if (cfg != null)
                {
                    if (string.IsNullOrWhiteSpace(cfg.ServerRootDirectory))
                        cfg.ServerRootDirectory = DetectServerRoot();
                    return cfg;
                }
            }
        }
        catch
        {
            // Fall back to defaults if config file is corrupt or unreadable.
        }

        return new LauncherConfig
        {
            ServerRootDirectory = DetectServerRoot()
        };
    }

    public void Save()
    {
        var json = JsonSerializer.Serialize(this, JsonOptions);
        File.WriteAllText(ConfigPath, json);
    }

    public static string DetectServerRoot()
    {
        var current = new DirectoryInfo(AppContext.BaseDirectory);
        for (int depth = 0; depth < 8 && current != null; depth++, current = current.Parent)
        {
            if (Directory.Exists(Path.Combine(current.FullName, "UndauntedMetagame")) &&
                Directory.Exists(Path.Combine(current.FullName, "UndauntedDeployServer")))
            {
                return current.FullName;
            }
        }

        return AppContext.BaseDirectory.TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);
    }

    public static string GetGameExePath(string gameDirectory) =>
        Path.Combine(gameDirectory, "Archon", "Binaries", "Win64", "Dauntless-Win64-Shipping.exe");

    public static string GetGameBinariesDir(string gameDirectory) =>
        Path.Combine(gameDirectory, "Archon", "Binaries", "Win64");

    public static bool IsValidGameDirectory(string? gameDirectory) =>
        !string.IsNullOrWhiteSpace(gameDirectory) && File.Exists(GetGameExePath(gameDirectory));
}
