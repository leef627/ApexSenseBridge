using Playnite.SDK;
using Playnite.SDK.Events;
using Playnite.SDK.Models;
using Playnite.SDK.Plugins;
using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using System.Windows.Controls;
using ApexSenseBridge.Common;

namespace ApexSenseBridge
{
    public class ApexSenseBridge : GenericPlugin
    {
        private static readonly ILogger logger = LogManager.GetLogger();
        private const string UpdateNotificationId = "ApexSenseBridge_UpdateAvailable";
        private readonly object sessionLock = new object();
        private readonly ApexSenseBridgeSettingsViewModel settings;
        private BridgeSession activeSession;
        private Guid activeGameId;
        private WidgetHost widgetHost;
        private Timer attachmentTimer;
        private uint lastAttachment;
        private bool tuningSent;
        private BridgePreferences preferences;
        private bool useResonance;

        // Read only controller and game preferences. Never write the Tray's settings.
        private sealed class GameForces
        {
            public int TriggerStrengthPercent { get; set; } = 100;
            public int VibrationStrengthPercent { get; set; } = 100;
        }

        private sealed class BridgePreferences : VirtualControllerPreferences
        {
            public string SelectedControllerKey { get; set; }
            public bool AudioHapticsEnabled { get; set; } = true;
            public bool AudioHapticsKeepGameVibration { get; set; } = true;
            public int AudioHapticsStrengthPercent { get; set; } = 100;
            public int AudioHapticsHoovesPercent { get; set; } = 80;
            public int AudioHapticsDelayMs { get; set; } = 104;
            public Dictionary<string, bool> AudioHapticsGames { get; set; }
            public Dictionary<string, GameForces> GameTunings { get; set; }
            public bool ExtendedVibrationAcknowledged { get; set; }

            internal static BridgePreferences Load()
            {
                var path = System.IO.Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                    "ApexSenseBridge", "tray_settings.json");
                try
                {
                    if (System.IO.File.Exists(path))
                        return new System.Web.Script.Serialization.JavaScriptSerializer()
                            .Deserialize<BridgePreferences>(System.IO.File.ReadAllText(path)) ?? new BridgePreferences();
                }
                catch (Exception ex) { logger.Warn(ex, "Could not read controller preferences."); }
                return new BridgePreferences();
            }

            internal bool Resonance(string game, bool supported)
            {
                if (DualBridgeEnabled) return false;
                if (AudioHapticsGames != null)
                    foreach (var pair in AudioHapticsGames)
                        if (string.Equals(pair.Key, game, StringComparison.OrdinalIgnoreCase)) return pair.Value;
                return AudioHapticsEnabled && !supported;
            }
        }

        public override Guid Id { get; } = Guid.Parse("e41b1737-6753-4b59-bc65-4fdd6a7df7f4");

        public ApexSenseBridge(IPlayniteAPI api) : base(api)
        {
            settings = new ApexSenseBridgeSettingsViewModel(this);
            Properties = new GenericPluginProperties
            {
                HasSettings = true
            };
        }

        public override void OnApplicationStarted(OnApplicationStartedEventArgs args)
        {
            base.OnApplicationStarted(args);

            try
            {
                widgetHost = new WidgetHost(() => PlayniteApi.ApplicationSettings.Language);
                widgetHost.Start();
            }
            catch (Exception ex)
            {
                logger.Warn(ex, "Game Bar widget host could not start.");
            }

            Task.Run(() => UpdateManager.CleanupUpdateLeftovers());

            if (settings.Settings.AutoCheckUpdates)
            {
                Task.Run(async () =>
                {
                    try
                    {
                        await Task.Delay(3000);

                        var result = await UpdateManager.CheckForUpdateAsync(null, settings.StatsInstallId());
                        settings.Settings.LastUpdateCheckUtc = DateTime.UtcNow;

                        if (result.IsUpdateAvailable && !string.IsNullOrWhiteSpace(result.SetupDownloadUrl))
                        {
                            logger.Info($"ApexSenseBridge update available: {result.TagName}");

                            PlayniteApi.Notifications.Add(new NotificationMessage(
                                UpdateNotificationId,
                                $"Une mise à jour ApexSenseBridge ({result.TagName}) est disponible. Cliquez ici pour l'installer silencieusement.",
                                NotificationType.Info,
                                () =>
                                {
                                    InstallUpdateWithProgress(result);
                                }));
                        }
                    }
                    catch (Exception ex)
                    {
                        logger.Warn(ex, "Background update check failed.");
                    }
                });
            }
        }

        private void InstallUpdateWithProgress(UpdateCheckResult result)
        {
            PlayniteApi.Dialogs.ActivateGlobalProgress(
                progressArgs =>
                {
                    progressArgs.CurrentProgressValue = 0;
                    progressArgs.Text = "Téléchargement de la mise à jour ApexSenseBridge...";

                    var progress = new Progress<double>(p =>
                    {
                        progressArgs.CurrentProgressValue = p;
                        progressArgs.Text = $"Téléchargement : {p:0}%";
                    });
                    var status = new Progress<string>(text =>
                    {
                        progressArgs.Text = text;
                    });

                    try
                    {
                        var outcome = UpdateManager.InstallUpdateAsync(
                            result.TagName,
                            result.SetupDownloadUrl,
                            result.UpdatePackageUrl,
                            ResolveBridgeExecutable(settings.Settings),
                            HasActiveBridgeSession,
                            progress,
                            status).GetAwaiter().GetResult();

                        switch (outcome.Outcome)
                        {
                            case UpdateInstallOutcome.Installed:
                                PlayniteApi.Notifications.Remove(UpdateNotificationId);
                                PlayniteApi.Dialogs.ShowMessage(
                                    $"La mise à jour {result.TagName} a été installée avec succès.\n\nVeuillez redémarrer Playnite pour recharger la nouvelle version de l'extension.",
                                    "ApexSenseBridge - Mise à jour");
                                break;
                            case UpdateInstallOutcome.InstalledRestartRequired:
                                PlayniteApi.Notifications.Remove(UpdateNotificationId);
                                PlayniteApi.Dialogs.ShowMessage(outcome.Message, "ApexSenseBridge - Mise à jour");
                                break;
                            default:
                                if (!string.IsNullOrWhiteSpace(outcome.Message))
                                {
                                    PlayniteApi.Dialogs.ShowErrorMessage(outcome.Message, "ApexSenseBridge");
                                }
                                break;
                        }
                    }
                    catch (Exception ex)
                    {
                        logger.Error(ex, "Failed to download and install update via notification.");
                        PlayniteApi.Dialogs.ShowErrorMessage($"Erreur lors de la mise à jour : {ex.Message}", "ApexSenseBridge");
                    }
                },
                new GlobalProgressOptions("Mise à jour ApexSenseBridge", false) { IsIndeterminate = false });
        }

        public override void OnGameStarting(OnGameStartingEventArgs args)
        {
            bool automatic;
            string detectionReason;
            var profile = settings.Settings.ResolveProfile(
                args.Game, out automatic, out detectionReason);
            if (profile == null)
            {
                return;
            }

            if (automatic)
            {
                logger.Info($"ApexSenseBridge automatically selected {profile.ProfileType} for " +
                            $"{args.Game.Name} from {detectionReason}.");
            }

            lock (sessionLock)
            {
                if (activeSession != null)
                {
                    CancelStartup(args, "Une autre session ApexSenseBridge est déjà active.");
                    return;
                }

                var bridgeExecutable = ResolveBridgeExecutable(settings.Settings);
                if (string.IsNullOrWhiteSpace(bridgeExecutable))
                {
                    CancelStartup(args,
                        "ApexSenseBridge.exe est introuvable. Sélectionnez l'exécutable dans les réglages de l'extension Playnite.");
                    return;
                }

                preferences = BridgePreferences.Load();
                BridgeProfileType detectedProfile;
                string catalogReason;
                useResonance = preferences.Resonance(args.Game.Name,
                    SupportedGameCatalog.TryResolve(args.Game, out detectedProfile, out catalogReason));
                var arguments = BuildBridgeArguments(profile);
                string error;
                var session = BridgeSession.TryStart(
                    bridgeExecutable,
                    arguments,
                    TimeSpan.FromSeconds(Math.Max(30, settings.Settings.InitializationTimeoutSeconds) +
                        (preferences.DualBridgeEnabled ? 45 : 0)),
                    msg => logger.Info(msg),
                    msg => logger.Error(msg),
                    out error, args.Game.Name, profile.ProfileType + " / APEX " + profile.ApexProfileSlot);
                if (session == null)
                {
                    CancelStartup(args, error);
                    return;
                }

                activeSession = session;
                activeGameId = args.Game.Id;
                logger.Info($"ApexSenseBridge ready for {args.Game.Name} ({args.Game.Id}).");
            }
        }

        public override void OnGameStarted(OnGameStartedEventArgs args)
        {
            base.OnGameStarted(args);
            uint pid;
            uint.TryParse(Convert.ToString(args.StartedProcessId), out pid);
            lock (sessionLock)
            {
                if (activeSession == null || activeGameId != args.Game.Id || preferences.DualBridgeEnabled) return;
                var owned = activeSession;
                var title = args.Game.Name;
                tuningSent = false;
                attachmentTimer?.Dispose();
                attachmentTimer = new Timer(_ => TuneAttachment(owned, title, pid), null, 0, 750);
            }
        }

        private void TuneAttachment(BridgeSession owned, string game, uint pid)
        {
            try
            {
                lock (sessionLock)
                {
                    if (activeSession != owned || owned.ProcessId == 0) return;
                    var session = BridgeSession.ReadActiveSession();
                    if (session == null || session.EngineProcessId != owned.ProcessId || session.ControllerLost ||
                        session.Phase != SessionPhase.Ready) return;
                    using (var client = SessionTuningClient.Open(session.Token))
                    {
                        var applied = client?.ReadApplied();
                        if (applied == null || applied.ControllerModel == 0 ||
                            (tuningSent && lastAttachment == applied.AttachmentId)) return;
                        var change = new SessionTuningChange { AttachmentId = applied.AttachmentId };
                        if (preferences.GameTunings != null)
                        {
                            foreach (var entry in preferences.GameTunings)
                            {
                                if (entry.Value == null || !string.Equals(entry.Key, game, StringComparison.OrdinalIgnoreCase)) continue;
                                var six = applied.ControllerModel == 6;
                                var high = preferences.ExtendedVibrationAcknowledged;
                                change.TriggerStrengthPercent = (uint)Math.Max(0, Math.Min(six && high ? 200 : 100,
                                    entry.Value.TriggerStrengthPercent));
                                change.VibrationStrengthPercent = (uint)Math.Max(0, Math.Min(six && !high ? 100 : 200,
                                    entry.Value.VibrationStrengthPercent));
                                break;
                            }
                        }
                        if (applied.ControllerModel == 6 && applied.AudioHapticsSupported)
                        {
                            change.AudioHaptics = useResonance;
                            change.AudioHapticsProcessId = pid;
                        }
                        if ((change.AudioHaptics.HasValue || change.TriggerStrengthPercent.HasValue) &&
                            !client.Submit(change)) return;
                        lastAttachment = applied.AttachmentId;
                        tuningSent = true;
                    }
                }
            }
            catch (Exception ex) { logger.Warn(ex, "Could not refresh bridge tuning."); }
        }

        public override void OnGameStopped(OnGameStoppedEventArgs args)
        {
            StopSession(args.Game.Id, "game stopped");
        }

        public override void OnGameStartupCancelled(OnGameStartupCancelledEventArgs args)
        {
            StopSession(args.Game.Id, "game startup cancelled");
        }

        public override void OnApplicationStopped(OnApplicationStoppedEventArgs args)
        {
            StopSession(null, "Playnite stopped");
            try { widgetHost?.Dispose(); }
            catch (Exception ex) { logger.Warn(ex, "Game Bar widget host did not stop cleanly."); }
            widgetHost = null;
        }

        public override IEnumerable<GameMenuItem> GetGameMenuItems(GetGameMenuItemsArgs args)
        {
            var games = args.Games?.ToList() ?? new List<Game>();
            var configured = games.Count == 1
                ? settings.Settings.FindProfile(games[0].Id)
                : null;
            var activation = configured?.ActivationMode ?? BridgeActivationMode.Automatic;
            var remapping = configured?.RemappingMode ?? TouchpadRemappingMode.Automatic;
            var apexProfile = configured?.ApexProfileSlot ?? 0;

            var automaticActivationLabel = "Automatique";
            var automaticRemappingLabel = "Automatique";
            BridgeProfileType detectedProfile;
            string ignoredReason;
            if (games.Count == 1 && AutomaticProfileDetector.TryDetect(
                    games[0], out detectedProfile, out ignoredReason))
            {
                automaticActivationLabel = "Automatique (jeu reconnu)";
                automaticRemappingLabel = "Automatique (" +
                    GameBridgeProfile.GetProfileDisplayName(detectedProfile) + ")";
            }

            yield return CreateMenuItem(
                "ApexSenseBridge|Activation",
                Mark(activation == BridgeActivationMode.Automatic) + automaticActivationLabel,
                action => SetActivations(action.Games, BridgeActivationMode.Automatic));
            yield return CreateMenuItem(
                "ApexSenseBridge|Activation",
                Mark(activation == BridgeActivationMode.Enabled) + "Activé",
                action => SetActivations(action.Games, BridgeActivationMode.Enabled));
            yield return CreateMenuItem(
                "ApexSenseBridge|Activation",
                Mark(activation == BridgeActivationMode.Disabled) + "Désactivé",
                action => SetActivations(action.Games, BridgeActivationMode.Disabled));

            yield return CreateMenuItem(
                "ApexSenseBridge|Remapping tactile",
                Mark(remapping == TouchpadRemappingMode.Automatic) + automaticRemappingLabel,
                action => SetRemappings(action.Games, TouchpadRemappingMode.Automatic));
            yield return CreateMenuItem(
                "ApexSenseBridge|Remapping tactile",
                Mark(remapping == TouchpadRemappingMode.None) + "Aucun",
                action => SetRemappings(action.Games, TouchpadRemappingMode.None));
            foreach (var choice in new[]
            {
                TouchpadRemappingMode.SpiderMan2,
                TouchpadRemappingMode.MilesMorales,
                TouchpadRemappingMode.GhostOfTsushima,
                TouchpadRemappingMode.Warframe,
                TouchpadRemappingMode.DeathStranding2,
                TouchpadRemappingMode.AlanWake2
            })
            {
                var selectedChoice = choice;
                yield return CreateMenuItem(
                    "ApexSenseBridge|Remapping tactile",
                    Mark(remapping == selectedChoice) +
                        GameBridgeProfile.GetRemappingDisplayName(selectedChoice),
                    action => SetRemappings(action.Games, selectedChoice));
            }

            yield return CreateMenuItem(
                "ApexSenseBridge|Profil APEX",
                Mark(apexProfile == 0) + "Conserver le profil actuel",
                action => SetApexProfiles(action.Games, 0));
            for (var slot = 1; slot <= 4; slot++)
            {
                var selectedSlot = slot;
                yield return CreateMenuItem(
                    "ApexSenseBridge|Profil APEX",
                    Mark(apexProfile == selectedSlot) + "Profil " + selectedSlot,
                    action => SetApexProfiles(action.Games, selectedSlot));
            }
        }

        private IEnumerable<GameMenuItem> GetLegacyGameMenuItems(GetGameMenuItemsArgs args)
        {
            var games = args.Games?.ToList() ?? new List<Game>();
            if (games.Count == 1)
            {
                var game = games[0];
                var profile = settings.Settings.FindProfile(game.Id);
                var isStandard = profile != null && profile.ProfileType == BridgeProfileType.StandardDualSense;
                var isSpiderMan2 = profile != null && profile.ProfileType == BridgeProfileType.SpiderMan2;
                var isDisabled = profile != null && profile.ProfileType == BridgeProfileType.Disabled;
                var isAutomatic = profile == null;

                yield return new GameMenuItem
                {
                    MenuSection = "ApexSenseBridge",
                    Description = (isStandard ? "✓ " : "   ") + "DualSense standard",
                    Action = action => SetProfiles(action.Games, BridgeProfileType.StandardDualSense)
                };
                yield return new GameMenuItem
                {
                    MenuSection = "ApexSenseBridge",
                    Description = (isSpiderMan2 ? "✓ " : "   ") + "Spider-Man 2",
                    Action = action => SetProfiles(action.Games, BridgeProfileType.SpiderMan2)
                };
                yield return new GameMenuItem
                {
                    MenuSection = "ApexSenseBridge",
                    Description = (isDisabled ? "✓ " : "   ") + "Désactiver pour ce jeu",
                    Action = action => DisableProfiles(action.Games)
                };
                yield return new GameMenuItem
                {
                    MenuSection = "ApexSenseBridge",
                    Description = (isAutomatic ? "✓ " : "   ") + "Utiliser la détection automatique",
                    Action = action => RestoreAutomaticProfiles(action.Games)
                };
            }
            else
            {
                yield return new GameMenuItem
                {
                    MenuSection = "ApexSenseBridge",
                    Description = "Activer le profil DualSense standard",
                    Action = action => SetProfiles(action.Games, BridgeProfileType.StandardDualSense)
                };
                yield return new GameMenuItem
                {
                    MenuSection = "ApexSenseBridge",
                    Description = "Activer le profil Spider-Man 2",
                    Action = action => SetProfiles(action.Games, BridgeProfileType.SpiderMan2)
                };
                yield return new GameMenuItem
                {
                    MenuSection = "ApexSenseBridge",
                    Description = "Désactiver pour la sélection",
                    Action = action => DisableProfiles(action.Games)
                };
                yield return new GameMenuItem
                {
                    MenuSection = "ApexSenseBridge",
                    Description = "Utiliser la détection automatique",
                    Action = action => RestoreAutomaticProfiles(action.Games)
                };
            }
        }

        public override ISettings GetSettings(bool firstRunSettings)
        {
            return settings;
        }

        public override UserControl GetSettingsView(bool firstRunSettings)
        {
            return new ApexSenseBridgeSettingsView();
        }

        internal string ResolveBridgeExecutable(ApexSenseBridgeSettings value)
        {
            return InstallLocator.ResolveEngine(value?.BridgeExecutablePath);
        }

        internal bool HasActiveBridgeSession()
        {
            if (!Monitor.TryEnter(sessionLock))
            {
                return true;
            }
            try
            {
                if (activeSession != null)
                {
                    return true;
                }
            }
            finally
            {
                Monitor.Exit(sessionLock);
            }
            return BridgeSession.ReadActiveSession() != null;
        }

        internal void SaveSettings(ApexSenseBridgeSettings value)
        {
            SavePluginSettings(value);
        }

        private string BuildBridgeArguments(GameBridgeProfile profile)
        {
            string gestureProfile;
            switch (profile.ProfileType)
            {
                case BridgeProfileType.SpiderMan2:
                    gestureProfile = "spider-man-2";
                    break;
                case BridgeProfileType.MilesMorales:
                    gestureProfile = "miles-morales";
                    break;
                case BridgeProfileType.GhostOfTsushima:
                    gestureProfile = "ghost-of-tsushima";
                    break;
                case BridgeProfileType.Warframe:
                    gestureProfile = "warframe";
                    break;
                case BridgeProfileType.DeathStranding2:
                    gestureProfile = "death-stranding-2";
                    break;
                case BridgeProfileType.AlanWake2:
                    gestureProfile = "alan-wake-2";
                    break;
                default:
                    gestureProfile = "none";
                    break;
            }
            var prefs = preferences ?? new BridgePreferences();
            var arguments = BridgeArguments.Build(
                gestureProfile,
                settings.Settings.EnableRumble,
                settings.Settings.HapticThresholdPercent,
                settings.Settings.SyncLightbar,
                profile.ApexProfileSlot,
                100,
                settings.Settings.VibrationStrengthPercent,
                settings.Settings.Apex4GyroStrengthPercent,
                settings.Settings.Apex4GyroYawStrengthPercent,
                settings.Settings.ZoneEmulation,
                settings.Settings.LightbarBrightnessPercent,
                audioHaptics: useResonance && !prefs.DualBridgeEnabled,
                audioHapticsStrengthPercent: prefs.AudioHapticsStrengthPercent,
                audioHapticsDelayMs: prefs.AudioHapticsDelayMs,
                audioHapticsHoovesPercent: prefs.AudioHapticsHoovesPercent,
                audioHapticsKeepGameVibration: prefs.AudioHapticsKeepGameVibration);
            arguments = prefs.SelectCommand(arguments) + prefs.PadArguments(prefs.ResolveXbox(profile.GameName));
            if (prefs.IsPersistent && !string.IsNullOrWhiteSpace(prefs.SelectedControllerKey) &&
                prefs.SelectedControllerKey.StartsWith(@"\\?\hid#", StringComparison.OrdinalIgnoreCase) &&
                prefs.SelectedControllerKey.IndexOf('"') < 0)
                arguments += " --device-path \"" + prefs.SelectedControllerKey + "\"";
            return arguments;
        }

        private static string Mark(bool selected)
        {
            return selected ? "✓ " : "   ";
        }

        private static GameMenuItem CreateMenuItem(
            string section,
            string description,
            Action<GameMenuItemActionArgs> action)
        {
            return new GameMenuItem
            {
                MenuSection = section,
                Description = description,
                Action = action
            };
        }

        private void SetActivations(
            IEnumerable<Game> games, BridgeActivationMode activationMode)
        {
            var list = games?.ToList() ?? new List<Game>();
            foreach (var game in list)
            {
                settings.Settings.SetActivation(game, activationMode);
            }
            settings.SaveNow();
            logger.Info($"ApexSenseBridge activation set to {activationMode} for {list.Count} game(s).");
        }

        private void SetRemappings(
            IEnumerable<Game> games, TouchpadRemappingMode remappingMode)
        {
            var list = games?.ToList() ?? new List<Game>();
            foreach (var game in list)
            {
                settings.Settings.SetRemapping(game, remappingMode);
            }
            settings.SaveNow();
            logger.Info($"ApexSenseBridge remapping set to {remappingMode} for {list.Count} game(s).");
        }

        private void SetApexProfiles(IEnumerable<Game> games, int slot)
        {
            var list = games?.ToList() ?? new List<Game>();
            foreach (var game in list)
            {
                settings.Settings.SetApexProfile(game, slot);
            }
            settings.SaveNow();
            logger.Info($"ApexSenseBridge onboard profile set to {slot} for {list.Count} game(s).");
        }

        private void SetProfiles(IEnumerable<Game> games, BridgeProfileType profileType)
        {
            var list = games?.ToList() ?? new List<Game>();
            foreach (var game in list)
            {
                settings.Settings.SetProfile(game, profileType);
            }
            settings.SaveNow();
            if (list.Count > 0)
            {
                var displayName = GameBridgeProfile.GetProfileDisplayName(profileType);
                PlayniteApi.Dialogs.ShowMessage(
                    $"Profil « {displayName} » activé pour {list.Count} jeu(x).",
                    "ApexSenseBridge");
            }
        }

        private void DisableProfiles(IEnumerable<Game> games)
        {
            var list = games?.ToList() ?? new List<Game>();
            foreach (var game in list)
            {
                settings.Settings.SetProfile(game, BridgeProfileType.Disabled);
            }
            settings.SaveNow();
            if (list.Count > 0)
            {
                PlayniteApi.Dialogs.ShowMessage(
                    $"ApexSenseBridge désactivé pour {list.Count} jeu(x).",
                    "ApexSenseBridge");
            }
        }

        private void RestoreAutomaticProfiles(IEnumerable<Game> games)
        {
            var list = games?.ToList() ?? new List<Game>();
            foreach (var game in list)
            {
                settings.Settings.RemoveProfile(game.Id);
            }
            settings.SaveNow();
            if (list.Count > 0)
            {
                PlayniteApi.Dialogs.ShowMessage(
                    $"Détection automatique restaurée pour {list.Count} jeu(x).",
                    "ApexSenseBridge");
            }
        }

        private void StopSession(Guid? gameId, string reason)
        {
            BridgeSession session = null;
            lock (sessionLock)
            {
                if (activeSession == null || (gameId.HasValue && activeGameId != gameId.Value))
                {
                    return;
                }
                attachmentTimer?.Dispose();
                attachmentTimer = null;
                session = activeSession;
                activeSession = null;
                activeGameId = Guid.Empty;
            }

            logger.Info($"Stopping ApexSenseBridge session: {reason}.");
            if (!session.StopAndEnsureExit(TimeSpan.FromSeconds(15), TimeSpan.FromSeconds(5)))
            {
                logger.Error("ApexSenseBridge did not stop within 15 seconds after the stop signal.");
            }
            session.Dispose();
        }

        private void CancelStartup(OnGameStartingEventArgs args, string message)
        {
            args.CancelStartup = true;
            logger.Error($"Game startup cancelled by ApexSenseBridge: {message}");
            PlayniteApi.Dialogs.ShowErrorMessage(message, "ApexSenseBridge");
        }

    }
}
