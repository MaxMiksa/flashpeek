[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$ExePath,
    [Parameter(Mandatory)][string]$FixturePath,
    [Parameter(Mandatory)][string]$MockupPath,
    [Parameter(Mandatory)][string]$OutputPath,
    [ValidateRange(128, 4096)][int]$Width = 1180,
    [ValidateRange(128, 4096)][int]$Height = 760,
    [string]$LiveOutputPath,
    [ValidateRange(0, 5000)][int]$SettleMilliseconds = 0
)

$ErrorActionPreference = 'Stop'
$exe = (Resolve-Path -LiteralPath $ExePath).ProviderPath
$fixture = (Resolve-Path -LiteralPath $FixturePath).ProviderPath
$mockup = (Resolve-Path -LiteralPath $MockupPath).ProviderPath
$output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputPath)
if ($output -ieq $mockup -or $output -ieq $fixture -or $output -ieq $exe) {
    throw 'Choose a different path for the comparison PNG.'
}
$liveOutput = if ($LiveOutputPath) {
    $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($LiveOutputPath)
} else { '' }
if ($liveOutput -in @($output, $mockup, $fixture, $exe)) {
    throw 'Choose a different path for the live PNG.'
}

# Use the inbox .NET Framework GDI+ references without installing a module.
if ($PSVersionTable.PSEdition -eq 'Core') {
    $launchArgs = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $PSCommandPath, '-ExePath', $exe,
        '-FixturePath', $fixture, '-MockupPath', $mockup, '-OutputPath', $output, '-Width', $Width, '-Height', $Height,
        '-SettleMilliseconds', $SettleMilliseconds)
    if ($liveOutput) { $launchArgs += @('-LiveOutputPath', $liveOutput) }
    & "$env:SystemRoot\System32\WindowsPowerShell\v1.0\powershell.exe" @launchArgs
    if ($LASTEXITCODE -ne 0) { throw 'The mockup comparison failed.' }
    return
}

if (!('FlashPeekMockupComparison' -as [type])) {
    Add-Type -ReferencedAssemblies 'System.Drawing.dll' -TypeDefinition @'
using System;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;

public static class FlashPeekMockupComparison
{
    [StructLayout(LayoutKind.Sequential)]
    private struct Rect { public int Left, Top, Right, Bottom; }
    private delegate bool EnumProc(IntPtr hwnd, IntPtr arg);

    [DllImport("user32.dll")] private static extern bool EnumWindows(EnumProc proc, IntPtr arg);
    [DllImport("user32.dll")] private static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern int GetClassName(IntPtr hwnd, StringBuilder name, int size);
    [DllImport("user32.dll")] private static extern bool IsWindowVisible(IntPtr hwnd);
    [DllImport("user32.dll")] private static extern bool GetWindowRect(IntPtr hwnd, out Rect rect);
    [DllImport("user32.dll")] private static extern bool GetClientRect(IntPtr hwnd, out Rect rect);
    [DllImport("user32.dll")] private static extern bool SetWindowPos(IntPtr hwnd, IntPtr after, int x, int y, int w, int h, uint flags);
    [DllImport("user32.dll")] private static extern IntPtr SetThreadDpiAwarenessContext(IntPtr value);
    [DllImport("user32.dll")] private static extern bool PostMessage(IntPtr hwnd, uint msg, IntPtr wp, IntPtr lp);
    [DllImport("user32.dll")] private static extern bool PrintWindow(IntPtr hwnd, IntPtr dc, uint flags);

    private static IntPtr FindPreview(int pid)
    {
        IntPtr found = IntPtr.Zero;
        EnumWindows(delegate(IntPtr hwnd, IntPtr ignored) {
            uint owner;
            GetWindowThreadProcessId(hwnd, out owner);
            if (owner != (uint)pid || !IsWindowVisible(hwnd)) return true;
            var name = new StringBuilder(64);
            GetClassName(hwnd, name, name.Capacity);
            if (name.ToString() != "FlashPeek.Native.Preview") return true;
            found = hwnd;
            return false;
        }, IntPtr.Zero);
        return found;
    }

    private static void ResizeClient(IntPtr hwnd, int w, int h)
    {
        for (int attempt = 0; attempt < 3; ++attempt)
        {
            Rect outer, client;
            if (!GetClientRect(hwnd, out client) || !GetWindowRect(hwnd, out outer))
                throw new InvalidOperationException("The preview window disappeared.");
            if (client.Right == w && client.Bottom == h) return;
            if (!SetWindowPos(hwnd, IntPtr.Zero, 0, 0, w + outer.Right - outer.Left - client.Right,
                h + outer.Bottom - outer.Top - client.Bottom, 0x0016))
                break;
        }
        Rect final;
        if (!GetClientRect(hwnd, out final) || final.Right != w || final.Bottom != h)
            throw new InvalidOperationException("Could not size the preview client to the requested dimensions.");
    }

    private static void Capture(string exe, string fixture, Bitmap live, int settleMilliseconds)
    {
        // Double any trailing separators so they don't escape the closing quote.
        string trimmed = fixture.TrimEnd('\\');
        string quoted = "\"" + trimmed + new string('\\', 2 * (fixture.Length - trimmed.Length)) + "\"";
        var start = new ProcessStartInfo(exe, "--new-window --read-only --bench-trace -- " + quoted);
        start.UseShellExecute = false;
        start.RedirectStandardOutput = true;
        start.EnvironmentVariables.Remove("FLASHPEEK_MOCKUP");
        var dpi = SetThreadDpiAwarenessContext(new IntPtr(-4)); // per-monitor v2, physical pixels
        try
        {
            using (var process = Process.Start(start))
            {
                IntPtr hwnd = IntPtr.Zero;
                try
                {
                    var ready = process.StandardOutput.ReadLineAsync();
                    if (!ready.Wait(20000) || ready.Result == null)
                        throw new InvalidOperationException("FlashPeek did not report a ready content frame.");
                    hwnd = FindPreview(process.Id);
                    if (hwnd == IntPtr.Zero) throw new InvalidOperationException("No native FlashPeek preview was found.");
                    ResizeClient(hwnd, live.Width, live.Height);
                    // The initial content frame need not include asynchronous secondary surfaces such as PDF thumbnails.
                    if (settleMilliseconds > 0) System.Threading.Thread.Sleep(settleMilliseconds);
                    using (var g = Graphics.FromImage(live))
                    {
                        g.Clear(Color.Magenta);
                        var dc = g.GetHdc();
                        try
                        {
                            if (!PrintWindow(hwnd, dc, 1)) // PW_CLIENTONLY
                                throw new InvalidOperationException("FlashPeek did not render its client area.");
                        }
                        finally { g.ReleaseHdc(dc); }
                    }
                    if (live.GetPixel(live.Width / 2, live.Height / 2).ToArgb() == Color.Magenta.ToArgb() &&
                        live.GetPixel(live.Width / 3, live.Height / 3).ToArgb() == Color.Magenta.ToArgb())
                        throw new InvalidOperationException("FlashPeek returned an empty capture.");
                }
                finally
                {
                    if (hwnd != IntPtr.Zero) PostMessage(hwnd, 0x0010, IntPtr.Zero, IntPtr.Zero); // WM_CLOSE
                    if (!process.WaitForExit(1000)) { process.Kill(); process.WaitForExit(); }
                }
            }
        }
        finally { if (dpi != IntPtr.Zero) SetThreadDpiAwarenessContext(dpi); }
    }

    private static void Fit(Bitmap reference, string path)
    {
        using (var image = Image.FromFile(path))
        using (var g = Graphics.FromImage(reference))
        {
            g.Clear(Color.FromArgb(245, 246, 248));
            g.InterpolationMode = InterpolationMode.HighQualityBicubic;
            double scale = Math.Min((double)reference.Width / image.Width, (double)reference.Height / image.Height);
            int w = Math.Max(1, (int)Math.Round(image.Width * scale, MidpointRounding.AwayFromZero));
            int h = Math.Max(1, (int)Math.Round(image.Height * scale, MidpointRounding.AwayFromZero));
            g.DrawImage(image, (reference.Width - w) / 2, (reference.Height - h) / 2, w, h);
        }
    }

    private static int[] Pixels(Bitmap image)
    {
        var data = image.LockBits(new Rectangle(0, 0, image.Width, image.Height),
                                  ImageLockMode.ReadOnly, PixelFormat.Format32bppRgb);
        try
        {
            var pixels = new int[image.Width * image.Height];
            for (int y = 0; y < image.Height; ++y)
                Marshal.Copy(IntPtr.Add(data.Scan0, y * data.Stride), pixels, y * image.Width, image.Width);
            return pixels;
        }
        finally { image.UnlockBits(data); }
    }

    private static double[] Diff(Bitmap a, Bitmap b, Bitmap diff)
    {
        int[] first = Pixels(a), second = Pixels(b);
        long sum = 0;
        int similar = 0;
        for (int i = 0; i < first.Length; ++i)
        {
            int r = Math.Abs(((first[i] >> 16) & 255) - ((second[i] >> 16) & 255));
            int g = Math.Abs(((first[i] >> 8) & 255) - ((second[i] >> 8) & 255));
            int blue = Math.Abs((first[i] & 255) - (second[i] & 255));
            sum += r + g + blue;
            if (Math.Max(r, Math.Max(g, blue)) <= 12) ++similar;
            first[i] = (Math.Min(255, r * 3) << 16) | (Math.Min(255, g * 3) << 8) | Math.Min(255, blue * 3);
        }
        var data = diff.LockBits(new Rectangle(0, 0, diff.Width, diff.Height), ImageLockMode.WriteOnly, PixelFormat.Format32bppRgb);
        try
        {
            for (int y = 0; y < diff.Height; ++y)
                Marshal.Copy(first, y * diff.Width, IntPtr.Add(data.Scan0, y * data.Stride), diff.Width);
        }
        finally { diff.UnlockBits(data); }
        return new[] { (double)sum / (first.Length * 3), 100.0 * similar / first.Length };
    }

    public static double[] Run(string exe, string fixture, string mockup, string output,
        string liveOutput, int w, int h, int settleMilliseconds)
    {
        const int pad = 12, header = 42;
        using (var live = new Bitmap(w, h, PixelFormat.Format32bppRgb))
        using (var reference = new Bitmap(w, h, PixelFormat.Format32bppRgb))
        using (var diff = new Bitmap(w, h, PixelFormat.Format32bppRgb))
        using (var board = new Bitmap(3 * w + 4 * pad, h + header + pad, PixelFormat.Format32bppRgb))
        {
            Capture(exe, fixture, live, settleMilliseconds);
            if (!String.IsNullOrEmpty(liveOutput))
            {
                Directory.CreateDirectory(Path.GetDirectoryName(liveOutput));
                live.Save(liveOutput, ImageFormat.Png);
            }
            Fit(reference, mockup);
            var metrics = Diff(live, reference, diff);
            using (var g = Graphics.FromImage(board))
            using (var font = new Font("Segoe UI", 15, FontStyle.Bold, GraphicsUnit.Pixel))
            {
                g.Clear(Color.FromArgb(24, 26, 32));
                string[] labels = { "Live FlashPeek", "Reference Mockup", "3x Amplified Diff" };
                Bitmap[] panels = { live, reference, diff };
                for (int i = 0; i < panels.Length; ++i)
                {
                    int x = pad + (w + pad) * i;
                    g.DrawString(labels[i], font, Brushes.White, x, 12);
                    g.DrawImageUnscaled(panels[i], x, header);
                }
            }
            Directory.CreateDirectory(Path.GetDirectoryName(output));
            board.Save(output, ImageFormat.Png);
            return metrics;
        }
    }
}
'@
}

$metrics = [FlashPeekMockupComparison]::Run($exe, $fixture, $mockup, $output, $liveOutput, $Width, $Height, $SettleMilliseconds)
"Comparison: $output"
if ($liveOutput) { "Live capture: $liveOutput" }
'MAE: {0:N3} / 255; pixels with max RGB delta <= 12: {1:N2}%' -f $metrics[0], $metrics[1]
