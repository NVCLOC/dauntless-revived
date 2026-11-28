using System.Drawing.Drawing2D;

namespace Dauntless143Launcher;

internal sealed class MainForm : Form
{
    private const int CompactHeight = 328;
    private const int ExpandedHeight = 560;

    private static readonly Color BgDark = Color.FromArgb(18, 22, 31);
    private static readonly Color CardDark = Color.FromArgb(28, 35, 49);
    private static readonly Color BorderDark = Color.FromArgb(46, 57, 79);
    private static readonly Color TextPrimary = Color.FromArgb(236, 241, 248);
    private static readonly Color TextMuted = Color.FromArgb(148, 163, 184);
    private static readonly Color AccentBlue = Color.FromArgb(47, 129, 247);
    private static readonly Color DangerRed = Color.FromArgb(207, 68, 78);
    private static readonly Color StateStopped = Color.FromArgb(100, 116, 139);
    private static readonly Color StateStarting = Color.FromArgb(234, 179, 8);
    private static readonly Color StateRunning = Color.FromArgb(34, 197, 94);
    private static readonly Color StateError = Color.FromArgb(239, 68, 68);

    private readonly LauncherConfig _config;
    private readonly BackendManager _backend = new();
    private CancellationTokenSource? _launchCts;

    private readonly TextBox _gameDirBox;
    private readonly Label _dllStatusLabel;
    private readonly Button _playButton;
    private readonly Button _stopButton;
    private readonly CheckBox _windowedCheck;
    private readonly Button _toggleLogsButton;

    private readonly StatusBadge _metaBadge;
    private readonly StatusBadge _deployBadge;
    private readonly StatusBadge _clientBadge;

    private readonly Panel _logsPanel;
    private readonly RichTextBox _logBox;
    private bool _logsExpanded;

    public MainForm()
    {
        _config = LauncherConfig.Load();

        Text = "Dauntless 1.4.3 Launcher";
        StartPosition = FormStartPosition.CenterScreen;
        FormBorderStyle = FormBorderStyle.FixedSingle;
        MaximizeBox = false;
        BackColor = BgDark;
        ForeColor = TextPrimary;
        Font = new Font("Segoe UI", 9.5f);
        ClientSize = new Size(640, CompactHeight);

        // Header
        var title = new Label
        {
            Text = "DAUNTLESS 1.4.3",
            Font = new Font("Segoe UI Semibold", 16f),
            ForeColor = TextPrimary,
            Location = new Point(22, 16),
            AutoSize = true
        };
        var subtitle = new Label
        {
            Text = "Offline / Self-Hosted Localhost Stack (Build 237438)",
            Font = new Font("Segoe UI", 9f),
            ForeColor = TextMuted,
            Location = new Point(24, 46),
            AutoSize = true
        };
        Controls.Add(title);
        Controls.Add(subtitle);

        // Game Folder Card
        var pathCard = CreateCard(new Point(22, 76), new Size(596, 86));
        var pathHeader = new Label
        {
            Text = "Dauntless 1.4.3 Game Folder",
            Font = new Font("Segoe UI Semibold", 9f),
            ForeColor = TextMuted,
            Location = new Point(14, 10),
            AutoSize = true
        };
        _gameDirBox = new TextBox
        {
            Location = new Point(14, 32),
            Size = new Size(478, 26),
            BackColor = BgDark,
            ForeColor = TextPrimary,
            BorderStyle = BorderStyle.FixedSingle,
            Text = _config.GameDirectory
        };
        _gameDirBox.TextChanged += (_, _) => OnGameDirectoryChanged();

        var browseBtn = CreateSecondaryButton("Browse...", new Point(500, 31), new Size(82, 27));
        browseBtn.Click += (_, _) => BrowseGameFolder();

        _dllStatusLabel = new Label
        {
            Location = new Point(14, 62),
            Size = new Size(568, 18),
            Font = new Font("Segoe UI", 8.5f),
            ForeColor = TextMuted
        };

        pathCard.Controls.AddRange(new Control[] { pathHeader, _gameDirBox, browseBtn, _dllStatusLabel });
        Controls.Add(pathCard);

        // Status Card
        var statusCard = CreateCard(new Point(22, 174), new Size(596, 72));
        var statusHeader = new Label
        {
            Text = "Service Status",
            Font = new Font("Segoe UI Semibold", 9f),
            ForeColor = TextMuted,
            Location = new Point(14, 10),
            AutoSize = true
        };
        _metaBadge = new StatusBadge("Metagame (61000)", new Point(14, 34), new Size(188, 28));
        _deployBadge = new StatusBadge("Deploy (61001)", new Point(210, 34), new Size(188, 28));
        _clientBadge = new StatusBadge("Game Client", new Point(406, 34), new Size(176, 28));
        statusCard.Controls.AddRange(new Control[] { statusHeader, _metaBadge, _deployBadge, _clientBadge });
        Controls.Add(statusCard);

        // Action Bar
        _playButton = new Button
        {
            Text = "Play",
            Location = new Point(22, 262),
            Size = new Size(150, 42),
            FlatStyle = FlatStyle.Flat,
            BackColor = AccentBlue,
            ForeColor = Color.White,
            Font = new Font("Segoe UI Semibold", 11f),
            Cursor = Cursors.Hand
        };
        _playButton.FlatAppearance.BorderSize = 0;
        _playButton.Click += async (_, _) => await HandlePlayClickedAsync();

        _stopButton = new Button
        {
            Text = "Stop All",
            Location = new Point(184, 262),
            Size = new Size(106, 42),
            FlatStyle = FlatStyle.Flat,
            BackColor = DangerRed,
            ForeColor = Color.White,
            Font = new Font("Segoe UI Semibold", 9.5f),
            Cursor = Cursors.Hand
        };
        _stopButton.FlatAppearance.BorderSize = 0;
        _stopButton.Click += (_, _) => HandleStopClicked();

        _windowedCheck = new CheckBox
        {
            Text = "Windowed (1280x720)",
            Location = new Point(308, 272),
            AutoSize = true,
            ForeColor = TextMuted,
            Checked = _config.WindowedMode
        };
        _windowedCheck.CheckedChanged += (_, _) =>
        {
            _config.WindowedMode = _windowedCheck.Checked;
            _config.Save();
        };

        _toggleLogsButton = CreateSecondaryButton("Logs ▾", new Point(526, 268), new Size(92, 30));
        _toggleLogsButton.Click += (_, _) => ToggleLogs();

        Controls.AddRange(new Control[] { _playButton, _stopButton, _windowedCheck, _toggleLogsButton });

        // Collapsible Logs Panel
        _logsPanel = CreateCard(new Point(22, 318), new Size(596, 224));
        _logsPanel.Visible = false;

        var logsHeader = new Label
        {
            Text = "Background Server Logs",
            Font = new Font("Segoe UI Semibold", 9f),
            ForeColor = TextMuted,
            Location = new Point(12, 8),
            AutoSize = true
        };
        var clearBtn = CreateSecondaryButton("Clear", new Point(458, 5), new Size(60, 24));
        var copyBtn = CreateSecondaryButton("Copy", new Point(524, 5), new Size(60, 24));

        _logBox = new RichTextBox
        {
            Location = new Point(10, 34),
            Size = new Size(576, 180),
            ReadOnly = true,
            BackColor = Color.FromArgb(11, 15, 22),
            ForeColor = Color.FromArgb(203, 213, 225),
            BorderStyle = BorderStyle.None,
            Font = new Font("Consolas", 8.5f),
            WordWrap = false
        };
        clearBtn.Click += (_, _) => _logBox.Clear();
        copyBtn.Click += (_, _) =>
        {
            if (_logBox.TextLength > 0) Clipboard.SetText(_logBox.Text);
        };

        _logsPanel.Controls.AddRange(new Control[] { logsHeader, clearBtn, copyBtn, _logBox });
        Controls.Add(_logsPanel);

        // Wire backend events
        _backend.LogReceived += (src, msg) => AppendLog(src, msg);
        _backend.StateChanged += (m, d, c) => UpdateBadgesSafe(m, d, c);

        FormClosing += (_, _) =>
        {
            _launchCts?.Cancel();
            _backend.Dispose();
        };

        RefreshGameDirStatus(trySyncDll: true);
    }

    private static Panel CreateCard(Point location, Size size)
    {
        var panel = new Panel
        {
            Location = location,
            Size = size,
            BackColor = CardDark
        };
        panel.Paint += (_, e) =>
        {
            using var pen = new Pen(BorderDark, 1);
            e.Graphics.DrawRectangle(pen, 0, 0, panel.Width - 1, panel.Height - 1);
        };
        return panel;
    }

    private static Button CreateSecondaryButton(string text, Point location, Size size)
    {
        var btn = new Button
        {
            Text = text,
            Location = location,
            Size = size,
            FlatStyle = FlatStyle.Flat,
            BackColor = Color.FromArgb(39, 49, 68),
            ForeColor = TextPrimary,
            Font = new Font("Segoe UI", 8.5f),
            Cursor = Cursors.Hand
        };
        btn.FlatAppearance.BorderColor = BorderDark;
        btn.FlatAppearance.BorderSize = 1;
        return btn;
    }

    private void BrowseGameFolder()
    {
        using var dialog = new FolderBrowserDialog
        {
            Description = "Select your Dauntless 1.4.3 folder (or its Archon\\Binaries\\Win64 folder)",
            UseDescriptionForTitle = true,
            SelectedPath = Directory.Exists(_gameDirBox.Text) ? _gameDirBox.Text : string.Empty
        };

        if (dialog.ShowDialog(this) == DialogResult.OK)
        {
            var normalized = LauncherConfig.NormalizeGameDirectory(dialog.SelectedPath);
            _gameDirBox.Text = normalized;
            _config.GameDirectory = normalized;
            _config.Save();
            RefreshGameDirStatus(trySyncDll: true);
        }
    }

    private void OnGameDirectoryChanged()
    {
        var normalized = LauncherConfig.NormalizeGameDirectory(_gameDirBox.Text);
        _config.GameDirectory = normalized;
        if (LauncherConfig.IsValidGameDirectory(normalized))
        {
            if (!_gameDirBox.Text.Equals(normalized, StringComparison.OrdinalIgnoreCase))
            {
                _gameDirBox.Text = normalized;
                _gameDirBox.SelectionStart = _gameDirBox.TextLength;
                return;
            }
            _config.Save();
            RefreshGameDirStatus(trySyncDll: true);
        }
        else
        {
            RefreshGameDirStatus(trySyncDll: false);
        }
    }

    private void SetPlayEnabled(bool enabled)
    {
        _playButton.Enabled = enabled;
        _playButton.BackColor = enabled ? AccentBlue : Color.FromArgb(51, 65, 85);
        _playButton.ForeColor = enabled ? Color.White : TextMuted;
    }

    private void RefreshGameDirStatus(bool trySyncDll)
    {
        if (!LauncherConfig.IsValidGameDirectory(_config.GameDirectory))
        {
            _dllStatusLabel.ForeColor = StateStarting;
            _dllStatusLabel.Text = "Select your Dauntless 1.4.3 root folder (or Archon\\Binaries\\Win64).";
            SetPlayEnabled(false);
            return;
        }

        SetPlayEnabled(true);
        try
        {
            if (trySyncDll)
            {
                var status = _backend.SyncInternalServerDll(_config);
                _dllStatusLabel.ForeColor = status.Contains("not found", StringComparison.OrdinalIgnoreCase)
                    ? StateStarting : StateRunning;
                _dllStatusLabel.Text = status;
            }
        }
        catch (Exception ex)
        {
            _dllStatusLabel.ForeColor = StateError;
            _dllStatusLabel.Text = $"DLL sync error: {ex.Message}";
        }
    }

    private async Task HandlePlayClickedAsync()
    {
        if (!HasBuiltBackends(_config.ServerRootDirectory))
        {
            using var dlg = new FolderBrowserDialog
            {
                Description = "Select your server folder (containing UndauntedMetagame and UndauntedDeployServer)",
                UseDescriptionForTitle = true,
                SelectedPath = Directory.Exists(_config.ServerRootDirectory) ? _config.ServerRootDirectory : string.Empty
            };
            if (dlg.ShowDialog(this) != DialogResult.OK || !HasBuiltBackends(dlg.SelectedPath))
            {
                MessageBox.Show(
                    this,
                    "Built backend servers (UndauntedMetagame\\dist\\server.js and UndauntedDeployServer\\dist\\server.js) were not found in the selected folder.",
                    "Dauntless 1.4.3 Launcher",
                    MessageBoxButtons.OK,
                    MessageBoxIcon.Error);
                return;
            }
            _config.ServerRootDirectory = dlg.SelectedPath;
            _config.Save();
            RefreshGameDirStatus(trySyncDll: true);
        }

        SetPlayEnabled(false);
        _playButton.Text = "Starting...";
        _launchCts?.Cancel();
        _launchCts = new CancellationTokenSource();

        try
        {
            await _backend.StartAndPlayAsync(_config, _launchCts.Token);
        }
        catch (OperationCanceledException)
        {
            AppendLog("Launcher", "Launch cancelled.");
        }
        catch (Exception ex)
        {
            AppendLog("Launcher", $"ERROR: {ex.Message}");
            if (!_logsExpanded) ToggleLogs();
            MessageBox.Show(this, ex.Message, "Dauntless 1.4.3 Launcher", MessageBoxButtons.OK, MessageBoxIcon.Error);
        }
        finally
        {
            _playButton.Text = "Play";
            SetPlayEnabled(LauncherConfig.IsValidGameDirectory(_config.GameDirectory));
        }
    }

    private static bool HasBuiltBackends(string? root) =>
        !string.IsNullOrWhiteSpace(root) &&
        File.Exists(Path.Combine(root, "UndauntedMetagame", "dist", "server.js")) &&
        File.Exists(Path.Combine(root, "UndauntedDeployServer", "dist", "server.js"));

    private void HandleStopClicked()
    {
        _launchCts?.Cancel();
        _backend.StopAll();
    }

    private void ToggleLogs()
    {
        _logsExpanded = !_logsExpanded;
        _logsPanel.Visible = _logsExpanded;
        _toggleLogsButton.Text = _logsExpanded ? "Logs ▴" : "Logs ▾";
        ClientSize = new Size(ClientSize.Width, _logsExpanded ? ExpandedHeight : CompactHeight);
    }

    private void UpdateBadgesSafe(ServiceState meta, ServiceState deploy, ServiceState client)
    {
        if (IsDisposed) return;
        if (InvokeRequired)
        {
            BeginInvoke(() => UpdateBadgesSafe(meta, deploy, client));
            return;
        }

        _metaBadge.SetState(meta);
        _deployBadge.SetState(deploy);
        _clientBadge.SetState(client);
    }

    private void AppendLog(string source, string message)
    {
        if (IsDisposed) return;
        if (InvokeRequired)
        {
            BeginInvoke(() => AppendLog(source, message));
            return;
        }

        var line = $"[{DateTime.Now:HH:mm:ss}] [{source}] {message}{Environment.NewLine}";
        if (_logBox.TextLength > 120_000)
            _logBox.Text = _logBox.Text[^60_000..];
        _logBox.AppendText(line);
        _logBox.SelectionStart = _logBox.TextLength;
        _logBox.ScrollToCaret();
    }

    private sealed class StatusBadge : Panel
    {
        private Color _dotColor = StateStopped;
        private readonly Label _label;

        public StatusBadge(string title, Point location, Size size)
        {
            Location = location;
            Size = size;
            BackColor = BgDark;
            DoubleBuffered = true;

            _label = new Label
            {
                Text = $"{title}: Stopped",
                Location = new Point(22, 5),
                Size = new Size(size.Width - 26, 18),
                ForeColor = TextPrimary,
                Font = new Font("Segoe UI", 8.5f),
                AutoEllipsis = true
            };
            Controls.Add(_label);
            Tag = title;
        }

        public void SetState(ServiceState state)
        {
            _dotColor = state switch
            {
                ServiceState.Running => StateRunning,
                ServiceState.Starting => StateStarting,
                ServiceState.Error => StateError,
                _ => StateStopped
            };
            _label.Text = $"{Tag}: {state}";
            Invalidate();
        }

        protected override void OnPaint(PaintEventArgs e)
        {
            base.OnPaint(e);
            e.Graphics.SmoothingMode = SmoothingMode.AntiAlias;
            using var pen = new Pen(BorderDark, 1);
            e.Graphics.DrawRectangle(pen, 0, 0, Width - 1, Height - 1);
            using var brush = new SolidBrush(_dotColor);
            e.Graphics.FillEllipse(brush, 8, (Height - 9) / 2, 9, 9);
        }
    }
}
