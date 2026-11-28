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
                    if (!string.IsNullOrWhiteSpace(cfg.GameDirectory))
                        cfg.GameDirectory = NormalizeGameDirectory(cfg.GameDirectory);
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

    /// <summary>
    /// Accepts the Dauntless 1.4.3 root folder, any subfolder (Archon, Binaries, Win64),
    /// or the full path to Dauntless-Win64-Shipping.exe, and resolves the root folder.
    /// </summary>
    public static string NormalizeGameDirectory(string? input)
    {
        if (string.IsNullOrWhiteSpace(input))
            return string.Empty;

        var trimmed = input.Trim().Trim('"').TrimEnd(Path.DirectorySeparatorChar, Path.AltDirectorySeparatorChar);

        if (File.Exists(trimmed) &&
            Path.GetFileName(trimmed).Equals("Dauntless-Win64-Shipping.exe", StringComparison.OrdinalIgnoreCase))
        {
            trimmed = Path.GetDirectoryName(trimmed) ?? trimmed;
        }

        // Direct root folder: <root>\Archon\Binaries\Win64\Dauntless-Win64-Shipping.exe
        if (File.Exists(Path.Combine(trimmed, "Archon", "Binaries", "Win64", "Dauntless-Win64-Shipping.exe")))
            return trimmed;

        // Selected Archon\
        if (File.Exists(Path.Combine(trimmed, "Binaries", "Win64", "Dauntless-Win64-Shipping.exe")))
            return Directory.GetParent(trimmed)?.FullName ?? trimmed;

        // Selected Archon\Binaries\
        if (File.Exists(Path.Combine(trimmed, "Win64", "Dauntless-Win64-Shipping.exe")))
            return Directory.GetParent(trimmed)?.Parent?.FullName ?? trimmed;

        // Selected Archon\Binaries\Win64\ (or any folder directly containing the shipping exe)
        if (File.Exists(Path.Combine(trimmed, "Dauntless-Win64-Shipping.exe")))
        {
            var win64 = new DirectoryInfo(trimmed);
            if (win64.Name.Equals("Win64", StringComparison.OrdinalIgnoreCase) &&
                win64.Parent?.Name.Equals("Binaries", StringComparison.OrdinalIgnoreCase) == true &&
                win64.Parent.Parent?.Name.Equals("Archon", StringComparison.OrdinalIgnoreCase) == true &&
                win64.Parent.Parent.Parent != null)
            {
                return win64.Parent.Parent.Parent.FullName;
            }
            return trimmed;
        }

        return trimmed;
    }

    public static string GetGameBinariesDir(string gameDirectory)
    {
        var normalized = NormalizeGameDirectory(gameDirectory);
        var standard = Path.Combine(normalized, "Archon", "Binaries", "Win64");
        if (File.Exists(Path.Combine(standard, "Dauntless-Win64-Shipping.exe")))
            return standard;
        if (File.Exists(Path.Combine(normalized, "Dauntless-Win64-Shipping.exe")))
            return normalized;
        return standard;
    }

    public static string GetGameExePath(string gameDirectory) =>
        Path.Combine(GetGameBinariesDir(gameDirectory), "Dauntless-Win64-Shipping.exe");

    public static bool IsValidGameDirectory(string? gameDirectory) =>
        !string.IsNullOrWhiteSpace(gameDirectory) && File.Exists(GetGameExePath(gameDirectory));
}
