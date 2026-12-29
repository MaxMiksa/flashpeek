using System;
using System.IO;
using System.Linq;
using System.Web.Script.Serialization;

internal static class UpdaterTests
{
    public static void Main(string[] args)
    {
        string root = Path.Combine(args[0], "updater-fixtures");
        string appData = Path.Combine(root, "appdata"), temp = Path.Combine(root, "temp");
        string localState = Path.Combine(root, "localstate"), pending = Path.Combine(localState, "update-state.json");
        Directory.CreateDirectory(temp);
        string marker = Path.Combine(root, "install-manifest.json"), feed = Path.Combine(root, "feed.json");
        string installer = Path.Combine(root, "fixture.exe");
        var now = new DateTime(2026, 11, 28, 5, 0, 0, DateTimeKind.Utc);
        var output = new StringWriter();
        var errors = new StringWriter();
        Func<string[], int> invoke = arguments => {
            output.GetStringBuilder().Clear();
            errors.GetStringBuilder().Clear();
            return PreviewUpdater.Run(arguments, root, appData, localState, temp, now, output, errors);
        };

        Require(invoke(new string[0]) == 2 && errors.ToString().StartsWith("FlashPeekUpdater: Usage: FlashPeekUpdater "),
            "branded updater usage and error prefix");
        Require(invoke(new[] { "--check", "--manifest", "bad://invalid" }) == 0 && Portable(output), "portable check guard");
        Require(invoke(new[] { "--update", "--manifest", "bad://invalid" }) == 0 && Portable(output), "portable update guard");
        Require(invoke(new[] { "--check-background" }) == 0 && !Directory.Exists(appData) &&
            !Directory.Exists(localState) && output.ToString() == "", "portable background guard");
        File.WriteAllText(marker, "{\"mode\":\"portable\"}");
        Require(invoke(new[] { "--check" }) == 0 && Portable(output), "non-installed marker guard");

        string[] order = { "1.0.0-alpha", "1.0.0-alpha.1", "1.0.0-alpha.beta", "1.0.0-beta",
            "1.0.0-beta.2", "1.0.0-beta.11", "1.0.0-rc.1", "1.0.0", "1.0.9", "1.0.100", "2.0.0" };
        for (int i = 1; i < order.Length; i++)
            Require(new SemVer(order[i - 1]).CompareTo(new SemVer(order[i])) < 0, "SemVer precedence: " + order[i]);
        Require(new SemVer("1.0.0+01").CompareTo(new SemVer("1.0.0+build")) == 0, "SemVer ignores metadata");
        Require(new SemVer("12345678901234567890.0.0").CompareTo(new SemVer("9999.0.0")) > 0, "large numeric identifiers");
        foreach (string bad in new[] { "01.0.0", "1.0", "1.0.0-01", "1.0.0\n", "1.0.0-a..b" })
        {
            try { new SemVer(bad); Require(false, "accepted invalid SemVer: " + bad); }
            catch (FormatException) { }
        }

        Json(marker, new { mode = "installed", version = "1.0.0", channel = "stable", feedUrl = feed });
        const string hash = "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD";
        Json(feed, new { version = "1.1.0", installerUrl = "fixture.exe", sha256 = hash, notes = "offline test" });
        File.WriteAllText(installer, "abc");
        string orphan = Path.Combine(temp, "FlashPeek-Setup-" + Guid.NewGuid().ToString("N") + ".exe");
        string active = Path.Combine(temp, "FlashPeek-Setup-" + Guid.NewGuid().ToString("N") + ".exe");
        string unrelated = Path.Combine(temp, "FlashPeek-Setup-unrelated.exe");
        foreach (var file in new[] { orphan, active, unrelated }) File.WriteAllText(file, "fixture");
        File.SetLastWriteTimeUtc(orphan, now.AddDays(-1));
        File.SetLastWriteTimeUtc(active, now);
        File.SetLastWriteTimeUtc(unrelated, now.AddDays(-1));
        Require(invoke(new[] { "--check-background" }) == 0 && output.ToString() == "" && errors.ToString() == "", "quiet background check");
        Require(!File.Exists(orphan) && File.Exists(active) && File.Exists(unrelated), "startup sweep removes only abandoned FlashPeek packages");
        File.Delete(active);
        File.Delete(unrelated);
        var state = new JavaScriptSerializer().Deserialize<System.Collections.Generic.Dictionary<string, string>>(File.ReadAllText(pending));
        Require(state["version"] == "1.1.0" && state["installerUrl"] == new Uri(installer).AbsoluteUri &&
            state["checkedAtUtc"] == now.ToString("O") && state["installedVersion"] == "1.0.0" &&
            state["channel"] == "stable" && state["feedUrl"] == feed, "background check publishes pending version metadata");
        string oldFeed = Path.Combine(root, "override.json");
        Json(oldFeed, new { version = "1.0.0", installerUrl = "fixture.exe", sha256 = hash, notes = "override" });
        Require(invoke(new[] { "--check", "--manifest", oldFeed }) == 0 && File.Exists(pending), "feed override leaves installed state alone");
        Require(invoke(new[] { "--check" }) == 0 && output.ToString().Contains("update available"), "installed check uses its feed");
        string[] dryRun = { "--update", "--manifest", feed, "--dry-run" };
        Require(invoke(dryRun) == 0 && output.ToString().Contains("verified (dry run)") && Empty(temp), "SHA-256 success (no execution or temp residue)");
        File.WriteAllText(installer, "tampered");
        Require(invoke(dryRun) != 0 && errors.ToString().Contains("SHA-256 mismatch") && Empty(temp), "SHA-256 tamper rejection and cleanup");
        Require(invoke(new[] { "--update" }) != 0 && errors.ToString().Contains("SHA-256 mismatch") && Empty(temp), "tampered installer blocked before hotkey stop");
        Json(feed, new { version = "1.0.0-rc.1", installerUrl = "fixture.exe", sha256 = hash, notes = "older" });
        Require(invoke(new[] { "--check-background" }) == 0 && File.Exists(pending), "throttled check preserves state");
        var record = Path.Combine(appData, "update-check.json");
        File.Delete(record);
        Require(invoke(new[] { "--check-background" }) == 0 && !File.Exists(pending), "background up to date removes pending state");
        Require(invoke(new[] { "--check" }) == 0 && output.ToString().Contains("up to date"), "no downgrade");

        File.Delete(feed); // The background check must swallow even a failed fetch and reserve the interval.
        File.Delete(record);
        Require(invoke(new[] { "--check-background" }) == 0 && output.ToString() == "" && errors.ToString() == "", "quiet background failure");
        Require(File.Exists(record) && !PreviewUpdater.ReserveCheck(appData, now.AddHours(23).AddMinutes(59)), "24-hour throttle");
        Require(PreviewUpdater.ReserveCheck(appData, now.AddHours(24)), "24-hour boundary");
        Require(PreviewUpdater.ReserveCheck(appData, now.AddHours(1)), "recover from future throttle record");
        Console.WriteLine("Updater portable guard, SemVer, SHA-256, pending state, orphan sweep and throttle tests passed.");
    }

    private static bool Portable(StringWriter output) { return output.ToString().Trim() == "portable mode: auto-update disabled"; }
    private static bool Empty(string path) { return !Directory.EnumerateFileSystemEntries(path).Any(); }
    private static void Json(string path, object value) { File.WriteAllText(path, new JavaScriptSerializer().Serialize(value)); }
    private static void Require(bool condition, string label) { if (!condition) throw new Exception(label); }
}
